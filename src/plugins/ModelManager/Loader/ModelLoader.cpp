/**
 * @file ModelLoader.cpp
 * @brief 零框架依赖的模型加载器实现
 *
 * 仅依赖 spdlog + nlohmann_json + OpenSSL::Crypto + dl + pthread。
 * 不链接 brpc/protobuf/yaml-cpp/dcp_common。
 * 由 dcp_model_manager 通过 dlopen + dlsym("CreateModelLoader") 构造实例。
 */

#include "ModelLoader.h"
#include "DylibLoader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#include "Log/Log.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

constexpr int kSigStringRef = 0;
constexpr int kSigCstr = 1;

// ===== model_info.json 解析 =====

std::string DerivePluginId(const std::string& name)
{
    if (name.empty()) return name;

    std::string r = name;
    r = std::regex_replace(r, std::regex("([a-z])([A-Z])"), "$1_$2");
    r = std::regex_replace(r, std::regex("([A-Z]+)([A-Z][a-z])"), "$1_$2");
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    r = std::regex_replace(r, std::regex("[^a-z0-9]+"), "_");
    r = std::regex_replace(r, std::regex("^_|_$"), "");
    return r.empty() ? name : r;
}

std::string DeriveAlgorithmFromFunction(const std::string& func, const std::string& pluginId)
{
    auto pos = func.rfind('_');
    std::string suffix = (pos != std::string::npos) ? func.substr(pos + 1) : func;
    for (auto& c : suffix) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return pluginId + "-" + suffix;
}

std::vector<std::string> NormalizeAlgoList(std::vector<std::string> algorithms)
{
    std::vector<std::string> normalized;
    normalized.reserve(algorithms.size());
    for (auto& a : algorithms) {
        if (!a.empty()) normalized.push_back(std::move(a));
    }
    std::sort(normalized.begin(), normalized.end());
    normalized.erase(std::unique(normalized.begin(), normalized.end()), normalized.end());
    return normalized;
}

bool ParseModelInfoJson(const nlohmann::json& j,
                        std::string* pluginId,
                        std::string* pluginVersion,
                        std::string* displayName,
                        std::string* libraryName,
                        std::string* calcFunctionName,
                        int* calcFuncSignature,
                        std::string* envScript,
                        std::vector<std::string>* algorithms,
                        std::string* error)
{
    std::string rawName = j.value("name", "");
    if (rawName.empty()) {
        *error = "model_info.json missing 'name' field";
        return false;
    }
    *pluginId = DerivePluginId(rawName);

    std::string version = j.value("version", "1.0");
    if (!version.empty() && (version[0] == 'V' || version[0] == 'v'))
        version = version.substr(1);
    *pluginVersion = version;

    *displayName = j.value("institution", rawName);

    algorithms->clear();
    if (j.contains("function") && j["function"].is_array()) {
        for (const auto& func : j["function"]) {
            algorithms->push_back(
                DeriveAlgorithmFromFunction(func.get<std::string>(), *pluginId));
        }
    }
    if (algorithms->empty())
        algorithms->push_back(*pluginId);

    *libraryName = j.value("dynamic_link_lib_name", "");
    *calcFunctionName = j.value("calc_function_name", "");
    *envScript = j.value("env_script", "");

    std::string sigStr = j.value("calc_func_signature", "string_ref");
    *calcFuncSignature = (sigStr == "cstr") ? kSigCstr : kSigStringRef;
    INFOLOG("[ModelLoader] calc_func_signature: raw='%s' -> active=%s",
            sigStr.c_str(),
            (*calcFuncSignature == kSigCstr) ? "cstr" : "string_ref");

    *algorithms = NormalizeAlgoList(std::move(*algorithms));
    return true;
}

// ===== SHA256 =====

std::string ComputeModelId(const std::string& jsonStr)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(jsonStr.data()), jsonStr.size(), hash);

    char modelId[32];
    for (int i = 0; i < 6; ++i) {
        snprintf(modelId + i * 2, 3, "%02x", hash[i]);
    }
    modelId[12] = '\0';
    return modelId;
}

// ===== catalog 解析与匹配 =====

struct BenchmarkModel {
    int id = -1;
    std::unordered_map<std::string, std::string> fields;
};

struct BenchmarkCatalog {
    std::string sourceFile;
    std::vector<BenchmarkModel> models;
};

bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog* catalog)
{
    std::ifstream ifs(jsonPath);
    if (!ifs.is_open()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& e) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return false;
    }

    catalog->sourceFile = jsonPath.substr(jsonPath.rfind('/') + 1);

    if (!j.contains("models") || !j["models"].is_array()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
        return false;
    }

    for (const auto& m : j["models"]) {
        BenchmarkModel model;
        std::string idStr = m.value("id", "");
        try { model.id = std::stoi(idStr); }
        catch (const std::exception&) { model.id = -1; }

        for (auto it = m.begin(); it != m.end(); ++it) {
            const std::string& key = it.key();
            if (key == "id") continue;
            std::string value;
            if (it.value().is_string()) value = it.value().get<std::string>();
            else if (it.value().is_number()) value = std::to_string(it.value().get<int>());
            else if (it.value().is_array() && !it.value().empty()) {
                if (it.value()[0].is_string()) value = it.value()[0].get<std::string>();
                else value = it.value()[0].dump();
            } else value = it.value().dump();
            model.fields[key] = value;
        }
        catalog->models.push_back(std::move(model));
    }

    if (catalog->models.empty()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: empty models in %s", jsonPath.c_str());
        return false;
    }
    INFOLOG("[ModelLoader] BenchmarkCatalog: loaded %s — %zu models",
            catalog->sourceFile.c_str(), catalog->models.size());
    return true;
}

std::string ExtractFieldValue(const nlohmann::json& json, const std::string& key)
{
    if (!json.contains(key)) return "";
    const auto& val = json[key];
    if (val.is_string()) return val.get<std::string>();
    if (val.is_array() && !val.empty()) {
        if (val[0].is_string()) return val[0].get<std::string>();
        return val[0].dump();
    }
    if (val.is_number()) return std::to_string(val.get<int>());
    if (val.is_boolean()) return val.get<bool>() ? "true" : "false";
    return val.dump();
}

bool DynamicMatchModel(const BenchmarkModel& model, const nlohmann::json& modelJson)
{
    for (const auto& kv : model.fields) {
        const std::string& key = kv.first;
        const std::string& expectedValue = kv.second;
        std::string actualValue = ExtractFieldValue(modelJson, key);
        if (actualValue.empty() && key == "model_version")
            actualValue = ExtractFieldValue(modelJson, "version");
        if (actualValue != expectedValue) return false;
    }
    return true;
}

int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson)
{
    nlohmann::json modelJson;
    try { modelJson = nlohmann::json::parse(modelInfoJson); }
    catch (const std::exception&) { return -1; }

    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty()) continue;
        if (DynamicMatchModel(model, modelJson)) {
            INFOLOG("[ModelLoader] BenchmarkCatalog: matched -> catalog id=%d (catalog=%s)",
                    model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

// ===== 环境注入 =====

const std::unordered_set<std::string> kManagedVars = {
    "PYTHONHOME", "PYTHONPATH", "PYTHONNOUSERSITE", "LD_LIBRARY_PATH",
    "PYTHONIOENCODING", "LC_ALL", "LANG",
    "PYTHONUSERBASE", "PYTHONDONTWRITEBYTECODE", "PYENV_VERSION",
    "VIRTUAL_ENV", "CONDA_DEFAULT_ENV", "CONDA_PREFIX",
};

int InjectRuntimeEnv(const std::string& scriptPath)
{
    if (scriptPath.empty()) return 0;

    std::string cmd = "bash -c 'source \"" + scriptPath + "\" >/dev/null 2>&1; env -0'";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe == nullptr) {
        ERRLOG("[ModelLoader] InjectRuntimeEnv: popen failed: %s", strerror(errno));
        return -1;
    }

    std::string output;
    std::array<char, 4096> buffer{};
    while (true) {
        size_t n = fread(buffer.data(), 1, buffer.size(), pipe);
        if (n == 0) break;
        output.append(buffer.data(), n);
    }
    int status = pclose(pipe);
    if (status != 0) {
        WARNLOG("[ModelLoader] InjectRuntimeEnv: source script exited non-zero: %s (status=%d)",
                scriptPath.c_str(), status);
    }

    std::unordered_set<std::string> seenInDump;
    size_t start = 0;
    while (start < output.size()) {
        size_t end = output.find('\0', start);
        if (end == std::string::npos) end = output.size();
        std::string entry = output.substr(start, end - start);
        start = (end < output.size()) ? end + 1 : output.size();

        size_t eq = entry.find('=');
        if (eq == std::string::npos) continue;
        std::string key = entry.substr(0, eq);
        std::string value = entry.substr(eq + 1);
        if (kManagedVars.count(key) == 0) continue;
        seenInDump.insert(key);
        setenv(key.c_str(), value.c_str(), 1);
        INFOLOG("[ModelLoader] InjectRuntimeEnv: setenv %s=%s", key.c_str(), value.c_str());
    }

    for (const auto& key : kManagedVars) {
        if (seenInDump.count(key) == 0 && getenv(key.c_str()) != nullptr) {
            unsetenv(key.c_str());
            INFOLOG("[ModelLoader] InjectRuntimeEnv: unsetenv %s", key.c_str());
        }
    }
    return 0;
}

}  // namespace

// ===== ModelLoader 实现 =====

ModelLoader* ModelLoader::Create(const std::string& modelDir, const std::string& catalogPath)
{
    fs::path dir(modelDir);
    fs::path jsonPath = dir / "model_info.json";

    if (!fs::exists(jsonPath)) {
        ERRLOG("[ModelLoader] model_info.json not found: %s", jsonPath.c_str());
        return nullptr;
    }

    std::ifstream ifs(jsonPath.string());
    if (!ifs.is_open()) {
        ERRLOG("[ModelLoader] Failed to open: %s", jsonPath.c_str());
        return nullptr;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string rawContent = oss.str();

    nlohmann::json modelInfoJson;
    try { modelInfoJson = nlohmann::json::parse(rawContent); }
    catch (const std::exception& e) {
        ERRLOG("[ModelLoader] Failed to parse model_info.json: %s", e.what());
        return nullptr;
    }
    const std::string normalizedJson = modelInfoJson.dump();

    auto loader = std::unique_ptr<ModelLoader>(new ModelLoader());

    std::string derivedPluginId, libraryName, calcFunctionName, envScript, displayName;
    std::string error;

    if (!ParseModelInfoJson(modelInfoJson, &derivedPluginId,
                            &loader->m_info.pluginVersion,
                            &displayName, &libraryName, &calcFunctionName,
                            &loader->m_calcFuncSignature, &envScript,
                            &loader->m_info.algorithms, &error)) {
        ERRLOG("[ModelLoader] ParseModelInfoJson failed: %s", error.c_str());
        return nullptr;
    }

    // SHA256 → pluginId
    loader->m_info.pluginId = ComputeModelId(rawContent);
    loader->m_info.modelInfoJson = normalizedJson;
    INFOLOG("[ModelLoader] pluginId=%s name=%s",
            loader->m_info.pluginId.c_str(), derivedPluginId.c_str());

    // catalog 匹配
    loader->m_info.catalogId = -1;
    if (!catalogPath.empty()) {
        BenchmarkCatalog catalog;
        if (ParseBenchmarkCatalog(catalogPath, &catalog)) {
            loader->m_info.catalogId = MatchSingleModel(catalog, normalizedJson);
            if (loader->m_info.catalogId >= 0) {
                INFOLOG("[ModelLoader] Catalog matched: pluginId=%s -> id=%d",
                        loader->m_info.pluginId.c_str(), loader->m_info.catalogId);
            }
        }
    }

    // 构建 .so 绝对路径
    std::error_code ec;
    std::string pluginBaseDir = fs::canonical(dir, ec).string();
    if (ec) pluginBaseDir = fs::absolute(dir).string();

    std::string libPath;
    if (!libraryName.empty()) libPath = pluginBaseDir + "/lib/" + libraryName;
    if (libPath.empty()) {
        ERRLOG("[ModelLoader] algorithm library path is empty");
        return nullptr;
    }

    // env 注入
    if (!envScript.empty()) {
        std::string envScriptPath = pluginBaseDir + "/" + envScript;
        if (fs::exists(envScriptPath)) InjectRuntimeEnv(envScriptPath);
        else WARNLOG("[ModelLoader] env_script not found: %s", envScriptPath.c_str());
    }

    // dlopen
    loader->m_dlHandle = DylibLoader::SafeDlopen(libPath, RTLD_NOW | RTLD_LOCAL);
    if (!loader->m_dlHandle) {
        return nullptr;
    }

    // dlsym
    if (calcFunctionName.empty()) {
        ERRLOG("[ModelLoader] calcFunctionName not set");
        return nullptr;
    }
    void* sym = dlsym(loader->m_dlHandle, calcFunctionName.c_str());
    if (!sym) {
        ERRLOG("[ModelLoader] dlsym failed: %s (%s)", calcFunctionName.c_str(), dlerror());
        return nullptr;
    }

    switch (loader->m_calcFuncSignature) {
        case kSigCstr:
            loader->m_calcFuncCstr = reinterpret_cast<decltype(loader->m_calcFuncCstr)>(sym);
            break;
        default:
            loader->m_calcFuncStringRef = reinterpret_cast<decltype(loader->m_calcFuncStringRef)>(sym);
            break;
    }

    INFOLOG("[ModelLoader] init complete: pluginId=%s algorithms=%zu catalogId=%d",
            loader->m_info.pluginId.c_str(), loader->m_info.algorithms.size(),
            loader->m_info.catalogId);

    return loader.release();
}

ModelLoader::~ModelLoader()
{
    if (m_dlHandle) {
        dlclose(m_dlHandle);
        m_dlHandle = nullptr;
    }
}

int ModelLoader::Execute(const std::string& inputJson, std::string& outputJson)
{
    switch (m_calcFuncSignature) {
        case kSigCstr: {
            const char* inputPtr = inputJson.c_str();
            char* rawOutput = nullptr;
            int rc = m_calcFuncCstr(inputPtr, &rawOutput);
            if (rawOutput) {
                if (rc == 0) outputJson.assign(rawOutput);
                free(rawOutput);
            }
            return rc;
        }
        default:
            return m_calcFuncStringRef(inputJson, outputJson);
    }
}

}  // namespace dcp

// ===== C 链接工厂 — dlsym 入口 =====

extern "C" dcp::ModelLoader* CreateModelLoader(const char* modelDir, const char* catalogPath)
{
    return dcp::ModelLoader::Create(
        modelDir ? modelDir : "",
        catalogPath ? catalogPath : "");
}
