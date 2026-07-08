/**
 * @file ModelLoader.cpp
 * @brief 零框架依赖的模型加载器实现
 */

#include "ModelLoader.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#include "Log/Log.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

// ===== 算法名推导（model_info.json 外部合约） =====

/// model_info.json 的 name(CamelCase) + function[] → 算法名列表
/// 例如 "HighFreqModel" + ["prec_cal","time_cal"] → ["high_freq_model-prec_cal","high_freq_model-time_cal"]
std::vector<std::string> DeriveAlgorithmNames(const nlohmann::json& modelJson)
{
    std::string rawName = modelJson.value("name", "");
    if (rawName.empty()) return {};

    // CamelCase → snake_case
    std::string snakeName;
    snakeName.reserve(rawName.size() + 8);
    bool prevUpper = false;
    bool prevLower = false;
    for (size_t i = 0; i < rawName.size(); ++i) {
        char ch = rawName[i];
        bool upper = std::isupper(static_cast<unsigned char>(ch));
        bool lower = std::islower(static_cast<unsigned char>(ch));
        if ((prevLower && upper) ||
            (prevUpper && upper && i + 1 < rawName.size() &&
             std::islower(static_cast<unsigned char>(rawName[i + 1])))) {
            snakeName.push_back('_');
        }
        if (upper || lower || std::isdigit(static_cast<unsigned char>(ch))) {
            snakeName.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        } else {
            snakeName.push_back('_');
        }
        prevUpper = upper;
        prevLower = lower;
    }
    while (!snakeName.empty() && snakeName.front() == '_') snakeName.erase(0, 1);
    while (!snakeName.empty() && snakeName.back() == '_') snakeName.pop_back();
    if (snakeName.empty()) snakeName = rawName;

    // function[] → {snakeName}-{func 最后 _ 后缀}
    std::vector<std::string> algorithms;
    if (modelJson.contains("function") && modelJson["function"].is_array()) {
        for (const auto& func : modelJson["function"]) {
            std::string name = func.get<std::string>();
            auto pos = name.rfind('_');
            std::string suffix = (pos != std::string::npos) ? name.substr(pos + 1) : name;
            for (auto& ch : suffix) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            algorithms.push_back(snakeName + "-" + suffix);
        }
    }
    if (algorithms.empty()) algorithms.push_back(snakeName);

    std::sort(algorithms.begin(), algorithms.end());
    algorithms.erase(std::unique(algorithms.begin(), algorithms.end()), algorithms.end());
    return algorithms;
}

// ===== model_info.json 解析 =====

struct ParsedModelInfo {
    std::string pluginVersion;
    std::string libraryName;
    std::string calcFunctionName;
    bool isCstr = false;
    std::string envScript;
    std::vector<std::string> algorithms;

    bool Parse(const nlohmann::json& modelJson, std::string& error)
    {
        if (modelJson.value("name", "") == "") {
            error = "model_info.json missing 'name' field";
            return false;
        }

        std::string version = modelJson.value("version", "1.0");
        if (!version.empty() && (version[0] == 'V' || version[0] == 'v'))
            version = version.substr(1);
        pluginVersion = version;

        algorithms = DeriveAlgorithmNames(modelJson);

        libraryName = modelJson.value("dynamic_link_lib_name", "");
        calcFunctionName = modelJson.value("calc_function_name", "");
        envScript = modelJson.value("env_script", "");

        std::string signatureStr = modelJson.value("calc_func_signature", "string_ref");
        isCstr = (signatureStr == "cstr");
        INFOLOG("[ModelLoader] calc_func_signature: raw='%s' -> %s",
                signatureStr.c_str(), isCstr ? "cstr" : "string_ref");

        return true;
    }
};

// ===== SHA256 =====

std::string ComputeModelId(const std::string& jsonStr)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(jsonStr.data()), jsonStr.size(), hash);

    char hexBuf[16];
    snprintf(hexBuf, sizeof(hexBuf), "%02x%02x%02x%02x%02x%02x",
             hash[0], hash[1], hash[2], hash[3], hash[4], hash[5]);
    return hexBuf;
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

bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog& catalog)
{
    std::ifstream fileStream(jsonPath);
    if (!fileStream.is_open()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json catalogJson;
    try { catalogJson = nlohmann::json::parse(fileStream); }
    catch (const std::exception& e) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return false;
    }

    catalog.sourceFile = jsonPath.substr(jsonPath.rfind('/') + 1);

    if (!catalogJson.contains("models") || !catalogJson["models"].is_array()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
        return false;
    }

    for (const auto& modelEntry : catalogJson["models"]) {
        BenchmarkModel model;
        std::string idStr = modelEntry.value("id", "");
        try {
            model.id = std::stoi(idStr);
        } catch (const std::exception&) {
            model.id = -1;
        }

        for (auto fieldIter = modelEntry.begin(); fieldIter != modelEntry.end(); ++fieldIter) {
            if (fieldIter.key() == "id") continue;
            model.fields[fieldIter.key()] = fieldIter.value().dump();
        }
        catalog.models.push_back(std::move(model));
    }

    if (catalog.models.empty()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: empty models in %s", jsonPath.c_str());
        return false;
    }
    INFOLOG("[ModelLoader] BenchmarkCatalog: loaded %s — %zu models",
            catalog.sourceFile.c_str(), catalog.models.size());
    return true;
}

int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson)
{
    nlohmann::json modelJson;
    try { modelJson = nlohmann::json::parse(modelInfoJson); }
    catch (const std::exception&) { return -1; }

    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty()) continue;
        bool matchFailed = false;
        for (const auto& field : model.fields) {
            std::string actualValue;
            if (modelJson.contains(field.first)) {
                actualValue = modelJson[field.first].dump();
            }
            if (actualValue != field.second) { matchFailed = true; break; }
        }
        if (!matchFailed) {
            INFOLOG("[ModelLoader] BenchmarkCatalog: matched -> catalog id=%d (catalog=%s)",
                    model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

// ===== 环境注入 =====

void SourceEnvScript(const std::string& scriptPath)
{
    std::string cmd = "bash -c 'source \"" + scriptPath + "\" >/dev/null 2>&1; env -0'";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) {
        WARNLOG("[ModelLoader] env script popen failed: %s", scriptPath.c_str());
        return;
    }

    std::string output;
    char readBuf[4096];
    while (size_t bytesRead = fread(readBuf, 1, sizeof(readBuf), pipe)) {
        output.append(readBuf, bytesRead);
    }
    pclose(pipe);

    size_t start = 0;
    while (start < output.size()) {
        size_t end = output.find('\0', start);
        if (end == std::string::npos) end = output.size();
        std::string entry = output.substr(start, end - start);
        start = (end < output.size()) ? end + 1 : output.size();

        size_t equalPos = entry.find('=');
        if (equalPos == std::string::npos) continue;
        setenv(entry.substr(0, equalPos).c_str(), entry.substr(equalPos + 1).c_str(), 1);
    }

    INFOLOG("[ModelLoader] env script sourced: %s", scriptPath.c_str());
}

}  // namespace

// ===== ModelLoader 实现 =====

ModelLoader::ModelLoader() = default;

ModelLoader::~ModelLoader()
{
    if (m_dlHandle) {
        dlclose(m_dlHandle);
    }
}

std::unique_ptr<ModelLoader> ModelLoader::Load(const std::string& modelDir,
                                                const std::string& catalogPath)
{
    fs::path dir(modelDir);
    fs::path jsonPath = dir / "model_info.json";

    // 1. 读取 model_info.json（需要原始内容做 SHA256）
    std::ifstream fileStream(jsonPath.string(), std::ios::ate);
    if (!fileStream.is_open()) {
        ERRLOG("[ModelLoader] Failed to open: %s", jsonPath.c_str());
        return nullptr;
    }
    std::string rawContent;
    rawContent.resize(fileStream.tellg());
    fileStream.seekg(0);
    fileStream.read(&rawContent[0], static_cast<std::streamsize>(rawContent.size()));
    fileStream.close();

    nlohmann::json modelJson = nlohmann::json::parse(rawContent);
    const std::string normalizedJson = modelJson.dump();

    // 2. 解析字段
    ParsedModelInfo parsed;
    std::string parseError;
    if (!parsed.Parse(modelJson, parseError)) {
        ERRLOG("[ModelLoader] %s", parseError.c_str());
        return nullptr;
    }

    auto loader = std::unique_ptr<ModelLoader>(new ModelLoader());

    // 3. SHA256 → pluginId
    loader->m_pluginId = ComputeModelId(rawContent);
    loader->m_modelInfoJson = normalizedJson;
    loader->m_pluginVersion = std::move(parsed.pluginVersion);
    loader->m_algorithms = std::move(parsed.algorithms);
    loader->m_isCstr = parsed.isCstr;

    INFOLOG("[ModelLoader] pluginId=%s algorithms=%zu",
            loader->m_pluginId.c_str(), loader->m_algorithms.size());

    // 4. catalog 匹配
    if (!catalogPath.empty()) {
        BenchmarkCatalog catalog;
        if (ParseBenchmarkCatalog(catalogPath, catalog)) {
            loader->m_catalogId = MatchSingleModel(catalog, normalizedJson);
            if (loader->m_catalogId >= 0) {
                INFOLOG("[ModelLoader] Catalog matched: pluginId=%s -> id=%d",
                        loader->m_pluginId.c_str(), loader->m_catalogId);
            }
        }
    }

    // 5. 构建 .so 路径
    std::error_code pathError;
    std::string pluginBaseDir = fs::canonical(dir, pathError).string();
    if (pathError) pluginBaseDir = fs::absolute(dir).string();

    std::string libPath;
    if (!parsed.libraryName.empty()) {
        libPath = pluginBaseDir + "/lib/" + parsed.libraryName;
    }
    if (libPath.empty()) {
        ERRLOG("[ModelLoader] algorithm library path is empty");
        return nullptr;
    }

    // 6. 环境注入
    if (!parsed.envScript.empty()) {
        std::string envPath = pluginBaseDir + "/" + parsed.envScript;
        if (fs::exists(envPath)) {
            SourceEnvScript(envPath);
        } else {
            WARNLOG("[ModelLoader] env_script not found: %s", envPath.c_str());
        }
    }

    // 7. dlopen
    if (!fs::exists(libPath)) {
        ERRLOG("[ModelLoader] algorithm .so not found: %s", libPath.c_str());
        return nullptr;
    }
    loader->m_dlHandle = dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!loader->m_dlHandle) {
        ERRLOG("[ModelLoader] dlopen failed: %s — %s", libPath.c_str(), dlerror());
        return nullptr;
    }

    // 8. dlsym
    if (parsed.calcFunctionName.empty()) {
        ERRLOG("[ModelLoader] calcFunctionName not set");
        return nullptr;
    }
    loader->m_funcPtr = dlsym(loader->m_dlHandle, parsed.calcFunctionName.c_str());
    if (!loader->m_funcPtr) {
        ERRLOG("[ModelLoader] dlsym failed: %s — %s",
               parsed.calcFunctionName.c_str(), dlerror());
        return nullptr;
    }
    INFOLOG("[ModelLoader] dlsym OK: %s", parsed.calcFunctionName.c_str());

    INFOLOG("[ModelLoader] init complete: pluginId=%s algorithms=%zu catalogId=%d",
            loader->m_pluginId.c_str(), loader->m_algorithms.size(), loader->m_catalogId);

    return loader;
}

int ModelLoader::Execute(const std::string& inputJson, std::string& outputJson)
{
    if (m_isCstr) {
        char* rawOutput = nullptr;
        int returnCode = reinterpret_cast<int (*)(const char*, char**)>(m_funcPtr)(inputJson.c_str(), &rawOutput);
        if (rawOutput) {
            if (returnCode == 0) outputJson.assign(rawOutput);
            free(rawOutput);
        }
        return returnCode;
    }
    return reinterpret_cast<int (*)(const std::string&, std::string&)>(m_funcPtr)(inputJson, outputJson);
}

// ===== C ABI — dlsym 入口 =====

extern "C" {

void* ModelLoaderInit(const char* modelDir, const char* catalogPath)
{
    auto loader = ModelLoader::Load(
        modelDir ? modelDir : "",
        catalogPath ? catalogPath : "");
    return loader.release();
}

int ModelLoaderExecute(void* handle, const char* inputJson, char** outputJson)
{
    if (!handle || !inputJson || !outputJson) return -1;

    auto* loader = static_cast<ModelLoader*>(handle);
    std::string output;
    int returnCode = loader->Execute(inputJson, output);
    if (returnCode == 0 && !output.empty()) {
        *outputJson = strdup(output.c_str());
    } else {
        *outputJson = nullptr;
    }
    return returnCode;
}

int ModelLoaderGetInfo(void* handle, ModelInfo* info)
{
    if (!handle || !info) return -1;

    auto* loader = static_cast<ModelLoader*>(handle);
    info->pluginId = strdup(loader->GetPluginId().c_str());
    info->pluginVersion = strdup(loader->GetVersion().c_str());
    info->modelInfoJson = strdup(loader->GetModelInfoJson().c_str());
    info->catalogId = loader->GetCatalogId();

    const auto& algos = loader->GetAlgorithms();
    info->algorithmCount = static_cast<int>(algos.size());
    if (info->algorithmCount > 0) {
        info->algorithms = static_cast<char**>(malloc(sizeof(char*) * info->algorithmCount));
        for (int i = 0; i < info->algorithmCount; ++i) {
            info->algorithms[i] = strdup(algos[i].c_str());
        }
    } else {
        info->algorithms = nullptr;
    }
    return 0;
}

void ModelLoaderDestroy(void* handle)
{
    delete static_cast<ModelLoader*>(handle);
}

}  // extern "C"

}  // namespace dcp
