/**
 * @file ModelLoader.cpp
 * @brief 零框架依赖的模型加载器实现
 *
 * 内部使用 C++ 实现，通过 C ABI 暴露给 dcp_model_manager（dlopen + dlsym）。
 * 零 brpc/protobuf/yaml-cpp/dcp_common 依赖。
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

#include "LoaderLog.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

// ===== 算法入口函数调用约定 =====

constexpr int kSigStringRef = 0;
constexpr int kSigCstr = 1;

// ===== model_info.json 解析（不依赖 my_config.h） =====

/// CamelCase → snake_case（等价于 CMake 端 dcp_name_to_plugin_id）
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

/// 从 function 名推导算法名（pluginId + "-" + suffix）
std::string DeriveAlgorithmFromFunction(const std::string& func, const std::string& pluginId)
{
    auto pos = func.rfind('_');
    std::string suffix = (pos != std::string::npos) ? func.substr(pos + 1) : func;
    for (auto& c : suffix) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return pluginId + "-" + suffix;
}

/// 算法名列表规范化：去空、排序、去重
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

/// 从已解析的 model_info.json JSON 对象填充字段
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
    // 必填字段：name → pluginId
    std::string rawName = j.value("name", "");
    if (rawName.empty()) {
        *error = "model_info.json missing 'name' field";
        return false;
    }
    *pluginId = DerivePluginId(rawName);

    // 版本号：去除前导 V/v
    std::string version = j.value("version", "1.0");
    if (!version.empty() && (version[0] == 'V' || version[0] == 'v'))
        version = version.substr(1);
    *pluginVersion = version;

    *displayName = j.value("institution", rawName);

    // function 数组 → 算法名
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

    // 调用约定（默认 string_ref）
    std::string sigStr = j.value("calc_func_signature", "string_ref");
    *calcFuncSignature = (sigStr == "cstr") ? kSigCstr : kSigStringRef;
    LOADER_INFOLOG("[ModelLoader] calc_func_signature: raw='%s' -> active=%s",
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
        LOADER_ERRLOG("[ModelLoader] BenchmarkCatalog: failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& e) {
        LOADER_ERRLOG("[ModelLoader] BenchmarkCatalog: invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return false;
    }

    catalog->sourceFile = jsonPath.substr(jsonPath.rfind('/') + 1);

    if (!j.contains("models") || !j["models"].is_array()) {
        LOADER_ERRLOG("[ModelLoader] BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
        return false;
    }

    for (const auto& m : j["models"]) {
        BenchmarkModel model;
        std::string idStr = m.value("id", "");
        try {
            model.id = std::stoi(idStr);
        } catch (const std::exception&) {
            model.id = -1;
        }

        for (auto it = m.begin(); it != m.end(); ++it) {
            const std::string& key = it.key();
            if (key == "id") continue;

            std::string value;
            if (it.value().is_string()) {
                value = it.value().get<std::string>();
            } else if (it.value().is_number()) {
                value = std::to_string(it.value().get<int>());
            } else if (it.value().is_array() && !it.value().empty()) {
                if (it.value()[0].is_string()) {
                    value = it.value()[0].get<std::string>();
                } else {
                    value = it.value()[0].dump();
                }
            } else {
                value = it.value().dump();
            }
            model.fields[key] = value;
        }
        catalog->models.push_back(std::move(model));
    }

    if (catalog->models.empty()) {
        LOADER_ERRLOG("[ModelLoader] BenchmarkCatalog: empty models in %s", jsonPath.c_str());
        return false;
    }

    LOADER_INFOLOG("[ModelLoader] BenchmarkCatalog: loaded %s — %zu models",
            catalog->sourceFile.c_str(), catalog->models.size());
    return true;
}

namespace {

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
        if (actualValue.empty() && key == "model_version") {
            actualValue = ExtractFieldValue(modelJson, "version");
        }
        if (actualValue != expectedValue) return false;
    }
    return true;
}

}  // namespace

int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson)
{
    nlohmann::json modelJson;
    try {
        modelJson = nlohmann::json::parse(modelInfoJson);
    } catch (const std::exception&) {
        return -1;
    }

    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty()) continue;
        if (DynamicMatchModel(model, modelJson)) {
            LOADER_INFOLOG("[ModelLoader] BenchmarkCatalog: matched -> catalog id=%d (catalog=%s)",
                    model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

// ===== 环境注入 =====

/// 托管变量白名单：仅这些变量允许被 env_script 注入/清退
const std::unordered_set<std::string> kManagedVars = {
    "PYTHONHOME", "PYTHONPATH", "PYTHONNOUSERSITE", "LD_LIBRARY_PATH",
    "PYTHONIOENCODING", "LC_ALL", "LANG",
    "PYTHONUSERBASE", "PYTHONDONTWRITEBYTECODE", "PYENV_VERSION",
    "VIRTUAL_ENV", "CONDA_DEFAULT_ENV", "CONDA_PREFIX",
};

/// source env_script 并 setenv 托管变量到当前进程
int InjectRuntimeEnv(const std::string& scriptPath)
{
    if (scriptPath.empty()) return 0;

    std::string cmd = "bash -c 'source \"" + scriptPath + "\" >/dev/null 2>&1; env -0'";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe == nullptr) {
        LOADER_ERRLOG("[ModelLoader] InjectRuntimeEnv: popen failed: %s", strerror(errno));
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
        LOADER_WARNLOG("[ModelLoader] InjectRuntimeEnv: source script exited non-zero: %s (status=%d)",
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
        LOADER_INFOLOG("[ModelLoader] InjectRuntimeEnv: setenv %s=%s", key.c_str(), value.c_str());
    }

    for (const auto& key : kManagedVars) {
        if (seenInDump.count(key) == 0 && getenv(key.c_str()) != nullptr) {
            unsetenv(key.c_str());
            LOADER_INFOLOG("[ModelLoader] InjectRuntimeEnv: unsetenv %s", key.c_str());
        }
    }

    return 0;
}

// ===== 内部实现（C ABI 不透明句柄） =====

struct LoaderHandle {
    ModelInfo info;
    void* dlHandle = nullptr;

    int (*calcFuncStringRef)(const std::string& input, std::string& output) = nullptr;
    int (*calcFuncCstr)(const char* input, char** output) = nullptr;
    int calcFuncSignature = kSigStringRef;

    // 持有分配的字符串，保证 info 中的指针有效
    std::string sPluginId;
    std::string sPluginVersion;
    std::string sDisplayName;
    std::string sLibraryName;
    std::string sCalcFunctionName;
    std::string sEnvScript;
    std::string sModelInfoJson;
    std::vector<std::string> sAlgorithms;
    std::vector<char*> sAlgorithmPtrs;  // 指向 sAlgorithms 各元素

    ~LoaderHandle() {
        if (dlHandle) {
            dlclose(dlHandle);
            dlHandle = nullptr;
        }
    }

    void BuildInfoPointers() {
        info.pluginId = sPluginId.empty() ? nullptr : &sPluginId[0];
        info.pluginVersion = sPluginVersion.empty() ? nullptr : &sPluginVersion[0];
        info.displayName = sDisplayName.empty() ? nullptr : &sDisplayName[0];
        info.libraryName = sLibraryName.empty() ? nullptr : &sLibraryName[0];
        info.calcFunctionName = sCalcFunctionName.empty() ? nullptr : &sCalcFunctionName[0];
        info.calcFuncSignature = calcFuncSignature;
        info.envScript = sEnvScript.empty() ? nullptr : &sEnvScript[0];
        info.modelInfoJson = sModelInfoJson.empty() ? nullptr : &sModelInfoJson[0];

        sAlgorithmPtrs.clear();
        for (auto& algo : sAlgorithms) {
            sAlgorithmPtrs.push_back(&algo[0]);
        }
        info.algorithms = sAlgorithmPtrs.empty() ? nullptr : sAlgorithmPtrs.data();
        info.algorithmCount = static_cast<int>(sAlgorithmPtrs.size());
    }

    int Execute(const std::string& inputJson, std::string& output) {
        switch (calcFuncSignature) {
            case kSigCstr: {
                const char* inputPtr = inputJson.c_str();
                char* rawOutput = nullptr;
                int rc = calcFuncCstr(inputPtr, &rawOutput);
                if (rawOutput) {
                    if (rc == 0) output.assign(rawOutput);
                    free(rawOutput);
                }
                return rc;
            }
            case kSigStringRef:
            default:
                return calcFuncStringRef(inputJson, output);
        }
    }
};

}  // namespace

// ===== C ABI 实现 =====

extern "C" {

void* model_loader_init(const char* modelDir, const char* catalogPath)
{
    if (!modelDir) return nullptr;

    fs::path dir(modelDir);
    fs::path jsonPath = dir / "model_info.json";

    if (!fs::exists(jsonPath)) {
        LOADER_ERRLOG("[ModelLoader] model_info.json not found: %s", jsonPath.c_str());
        return nullptr;
    }

    // 1. 读取 model_info.json
    std::ifstream ifs(jsonPath.string());
    if (!ifs.is_open()) {
        LOADER_ERRLOG("[ModelLoader] Failed to open: %s", jsonPath.c_str());
        return nullptr;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string rawContent = oss.str();

    nlohmann::json modelInfoJson;
    try {
        modelInfoJson = nlohmann::json::parse(rawContent);
    } catch (const std::exception& e) {
        LOADER_ERRLOG("[ModelLoader] Failed to parse model_info.json: %s", e.what());
        return nullptr;
    }
    const std::string normalizedJson = modelInfoJson.dump();

    // 2. 解析 model_info.json 字段
    auto handle = std::make_unique<LoaderHandle>();
    std::string derivedPluginId;
    std::string error;

    if (!ParseModelInfoJson(modelInfoJson,
                            &derivedPluginId,
                            &handle->sPluginVersion,
                            &handle->sDisplayName,
                            &handle->sLibraryName,
                            &handle->sCalcFunctionName,
                            &handle->calcFuncSignature,
                            &handle->sEnvScript,
                            &handle->sAlgorithms,
                            &error)) {
        LOADER_ERRLOG("[ModelLoader] ParseModelInfoJson failed: %s", error.c_str());
        return nullptr;
    }

    // 3. SHA256 → pluginId
    handle->sPluginId = ComputeModelId(rawContent);
    handle->sModelInfoJson = normalizedJson;
    LOADER_INFOLOG("[ModelLoader] pluginId=%s name=%s", handle->sPluginId.c_str(), derivedPluginId.c_str());

    // 4. catalog 匹配
    handle->info.catalogId = -1;
    if (catalogPath && catalogPath[0] != '\0') {
        BenchmarkCatalog catalog;
        if (ParseBenchmarkCatalog(catalogPath, &catalog)) {
            handle->info.catalogId = MatchSingleModel(catalog, normalizedJson);
            if (handle->info.catalogId >= 0) {
                LOADER_INFOLOG("[ModelLoader] Catalog matched: pluginId=%s -> id=%d",
                        handle->sPluginId.c_str(), handle->info.catalogId);
            }
        }
    }

    // 5. 构建 .so 绝对路径
    std::error_code ec;
    std::string pluginBaseDir = fs::canonical(dir, ec).string();
    if (ec) pluginBaseDir = fs::absolute(dir).string();

    std::string libPath;
    if (!handle->sLibraryName.empty()) {
        libPath = pluginBaseDir + "/lib/" + handle->sLibraryName;
    }
    if (libPath.empty()) {
        LOADER_ERRLOG("[ModelLoader] algorithm library path is empty");
        return nullptr;
    }

    LOADER_INFOLOG("[ModelLoader] pluginBaseDir=%s libPath=%s", pluginBaseDir.c_str(), libPath.c_str());

    // 6. env 注入
    if (!handle->sEnvScript.empty()) {
        std::string envScriptPath = pluginBaseDir + "/" + handle->sEnvScript;
        if (fs::exists(envScriptPath)) {
            InjectRuntimeEnv(envScriptPath);
        } else {
            LOADER_WARNLOG("[ModelLoader] env_script not found: %s", envScriptPath.c_str());
        }
    }

    // 7. dlopen 算法 .so（SafeDlopen + 前置诊断）
    handle->dlHandle = DylibLoader::SafeDlopen(libPath, RTLD_NOW | RTLD_LOCAL);
    if (!handle->dlHandle) {
        LOADER_ERRLOG("[ModelLoader] SafeDlopen failed: %s (%s)", libPath.c_str(), dlerror());
        return nullptr;
    }

    // 8. dlsym 算法入口函数
    if (handle->sCalcFunctionName.empty()) {
        LOADER_ERRLOG("[ModelLoader] calcFunctionName not set");
        return nullptr;
    }

    void* sym = dlsym(handle->dlHandle, handle->sCalcFunctionName.c_str());
    if (!sym) {
        LOADER_ERRLOG("[ModelLoader] dlsym failed: %s (%s)",
               handle->sCalcFunctionName.c_str(), dlerror());
        return nullptr;
    }
    LOADER_INFOLOG("[ModelLoader] dlsym OK: func=%s sym=%p",
            handle->sCalcFunctionName.c_str(), sym);

    switch (handle->calcFuncSignature) {
        case kSigCstr:
            handle->calcFuncCstr = reinterpret_cast<decltype(handle->calcFuncCstr)>(sym);
            break;
        case kSigStringRef:
        default:
            handle->calcFuncStringRef = reinterpret_cast<decltype(handle->calcFuncStringRef)>(sym);
            break;
    }

    // 9. 构建 info 指针
    handle->BuildInfoPointers();

    LOADER_INFOLOG("[ModelLoader] init complete: pluginId=%s algorithms=%d catalogId=%d",
            handle->sPluginId.c_str(), handle->info.algorithmCount, handle->info.catalogId);

    return handle.release();
}

int model_loader_execute(void* handle, const char* inputJson, char** outputJson)
{
    if (!handle || !inputJson || !outputJson) return -1;

    auto* h = static_cast<LoaderHandle*>(handle);
    std::string output;
    int rc = h->Execute(std::string(inputJson), output);

    if (rc == 0 && !output.empty()) {
        *outputJson = strdup(output.c_str());
    } else {
        *outputJson = nullptr;
    }

    return rc;
}

int model_loader_get_info(void* handle, ModelInfo* info)
{
    if (!handle || !info) return -1;

    auto* h = static_cast<LoaderHandle*>(handle);
    *info = h->info;
    return 0;
}

void model_loader_destroy(void* handle)
{
    if (handle) {
        auto* h = static_cast<LoaderHandle*>(handle);
        delete h;
    }
}

}  // extern "C"

}  // namespace dcp
