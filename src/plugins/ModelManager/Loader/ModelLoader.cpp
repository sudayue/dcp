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
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#ifdef __linux__
#include <elf.h>
#endif

#include "Log/Log.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

// ===== 常量 =====

/// metadataDigest 取 SHA256 前 N 字节（2N hex 字符）。16 字节 = 128 bit，碰撞面足够。
constexpr int kMetadataDigestBytes = 16;

// ===== model_info.json 解析 =====

struct ParsedModelInfo
{
    std::string name;
    std::string pluginVersion;
    std::string libraryName;
    std::string calcFunctionName;
    std::string signature;
    std::string ldLibraryPath;
    std::vector<std::string> algorithms;
    size_t maxPayloadBytes = 16 * 1024 * 1024;
    size_t maxResultBytes = 32 * 1024 * 1024;
    size_t maxConcurrency = 1;
    size_t maxQueueDepth = 64;

    bool Parse(const nlohmann::json& modelJson, std::string& error)
    {
        name = modelJson.value("name", "");
        if (name.empty()) {
            error = "model_info.json missing 'name' field";
            return false;
        }

        std::string version = modelJson.value("version", "1.0");
        if (!version.empty() && (version[0] == 'V' || version[0] == 'v')) {
            version = version.substr(1);
        }
        pluginVersion = version;

        // function[] 原样作为算法名；缺失/空则回退 [name]。
        // 算法名仅作插件侧"是否在册"校验，不参与 Master/Worker 路由（路由按 plugin_id），
        // 故无需构造可读/带命名空间的名称。
        if (modelJson.contains("function") && modelJson["function"].is_array()) {
            for (const auto& func : modelJson["function"]) {
                if (func.is_string())
                    algorithms.push_back(func.get<std::string>());
            }
        }
        if (algorithms.empty()) {
            algorithms.push_back(modelJson.value("name", ""));
        }
        std::sort(algorithms.begin(), algorithms.end());
        algorithms.erase(std::unique(algorithms.begin(), algorithms.end()), algorithms.end());

        libraryName = modelJson.value("dynamic_link_lib_name", "");
        calcFunctionName = modelJson.value("calc_function_name", "");
        ldLibraryPath = modelJson.value("ld_library_path", "");

        signature = modelJson.value("calc_func_signature", "string_ref");
        if (signature != "string_ref" && signature != "cstr" && signature != "dcp_model_api_v1") {
            error = "不支持的 calc_func_signature: " + signature;
            return false;
        }
        const auto readPositiveSize = [&modelJson, &error](const char* key, size_t defaultValue) {
            const auto value = modelJson.value<std::int64_t>(key, static_cast<std::int64_t>(defaultValue));
            if (value <= 0) {
                error = std::string(key) + " 必须大于 0";
                return size_t{0};
            }
            return static_cast<size_t>(value);
        };
        maxPayloadBytes = readPositiveSize("max_payload_bytes", maxPayloadBytes);
        maxResultBytes = readPositiveSize("max_result_bytes", maxResultBytes);
        maxConcurrency = readPositiveSize("max_concurrency", maxConcurrency);
        maxQueueDepth = readPositiveSize("max_queue_depth", maxQueueDepth);
        if (!error.empty()) {
            return false;
        }
        INFOLOG("模型 ABI: %s, concurrency=%zu queue=%zu", signature.c_str(), maxConcurrency, maxQueueDepth);

        return true;
    }
};

// ===== 文件读取 =====

bool ReadFileContent(const fs::path& path, std::string& content, std::string& error)
{
    std::ifstream fileStream(path, std::ios::ate | std::ios::binary);
    if (!fileStream.is_open()) {
        error = "failed to open: " + path.string();
        return false;
    }
    std::ifstream::pos_type pos = fileStream.tellg();
    if (pos < 0) {
        error = "tellg failed: " + path.string();
        return false;
    }
    content.resize(static_cast<size_t>(pos));
    fileStream.seekg(0);
    fileStream.read(&content[0], static_cast<std::streamsize>(content.size()));
    return true;
}

// ===== plugin_id（name 规范化：小写、非字母数字转 _、折叠并裁剪首尾下划线） =====

std::string NormalizePluginId(const std::string& name)
{
    std::string expanded;
    expanded.reserve(name.size());
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            expanded.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        } else {
            expanded.push_back('_');
        }
    }
    // 折叠连续下划线并裁剪首尾下划线（prevUnderscore 初值 true 用于裁剪前导）
    std::string result;
    result.reserve(expanded.size());
    bool prevUnderscore = true;
    for (char c : expanded) {
        if (c == '_') {
            if (!prevUnderscore) {
                result.push_back('_');
                prevUnderscore = true;
            }
        } else {
            result.push_back(c);
            prevUnderscore = false;
        }
    }
    return result;
}

// ===== metadataDigest（SHA256 前 16 字节） =====

std::string ComputeMetadataDigest(const std::string& normalizedJson)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(normalizedJson.data()), normalizedJson.size(), hash);

    std::string hex;
    hex.reserve(kMetadataDigestBytes * 2);
    char buf[3];
    for (int i = 0; i < kMetadataDigestBytes; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", hash[i]);
        hex.append(buf, 2);
    }
    return hex;
}

// ===== catalog 解析与匹配 =====

struct BenchmarkModel
{
    int id = -1;
    std::unordered_map<std::string, std::string> fields;
};

struct BenchmarkCatalog
{
    std::string sourceFile;
    std::vector<BenchmarkModel> models;
};

/// 提取 json 值的可比较字符串：数组取首元素 dump，标量直接 dump
std::string ExtractFieldValue(const nlohmann::json& value)
{
    if (value.is_array() && !value.empty()) {
        return value[0].dump();
    }
    return value.dump();
}

/// 从 modelJson 取字段值；model_version 缺失时回退到 version（与旧版契约一致）
std::string ExtractModelField(const nlohmann::json& modelJson, const std::string& key)
{
    if (modelJson.contains(key)) {
        return ExtractFieldValue(modelJson[key]);
    }
    if (key == "model_version" && modelJson.contains("version")) {
        return ExtractFieldValue(modelJson["version"]);
    }
    return std::string();
}

bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog& catalog)
{
    std::ifstream fileStream(jsonPath);
    if (!fileStream.is_open()) {
        ERRLOG("failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json catalogJson;
    try {
        catalogJson = nlohmann::json::parse(fileStream);
    } catch (const std::exception& e) {
        ERRLOG("invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return false;
    }

    catalog.sourceFile = jsonPath.substr(jsonPath.rfind('/') + 1);

    if (!catalogJson.contains("models") || !catalogJson["models"].is_array()) {
        ERRLOG("missing 'models' array in %s", jsonPath.c_str());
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
            if (fieldIter.key() == "id")
                continue;
            model.fields[fieldIter.key()] = ExtractFieldValue(fieldIter.value());
        }
        catalog.models.push_back(std::move(model));
    }

    if (catalog.models.empty()) {
        ERRLOG("empty models in %s", jsonPath.c_str());
        return false;
    }
    INFOLOG("loaded %s - %zu models", catalog.sourceFile.c_str(), catalog.models.size());
    return true;
}

int MatchSingleModel(const BenchmarkCatalog& catalog, const nlohmann::json& modelJson)
{
    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty())
            continue;
        bool matchFailed = false;
        for (const auto& field : model.fields) {
            if (ExtractModelField(modelJson, field.first) != field.second) {
                matchFailed = true;
                break;
            }
        }
        if (!matchFailed) {
            INFOLOG("matched -> catalog id=%d (catalog=%s)", model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

// ===== ELF 架构 preflight =====

#ifdef __linux__

#if defined(__x86_64__)
constexpr int kHostElfMachine = EM_X86_64;
constexpr const char* kHostArchName = "x86_64";
#elif defined(__aarch64__)
constexpr int kHostElfMachine = EM_AARCH64;
constexpr const char* kHostArchName = "aarch64";
#else
constexpr int kHostElfMachine = 0;
constexpr const char* kHostArchName = "unknown";
#endif

/// 读取 .so 的 ELF class 与 e_machine
bool ReadElfHeader(const std::string& libPath, int& elfClass, int& elfMachine)
{
    int fd = ::open(libPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;

    // 用 Elf64_Ehdr 而非 unsigned char[]：EI_CLASS 与 e_machine 偏移在 32/64 位
    // ELF 中一致，统一按 64 位读取即可；ARM 平台要求对齐（-Wcast-align）。
    Elf64_Ehdr ehdr;
    ssize_t n = ::read(fd, &ehdr, sizeof(ehdr));
    ::close(fd);
    if (n < static_cast<ssize_t>(sizeof(ehdr)))
        return false;

    const auto* raw = reinterpret_cast<const unsigned char*>(&ehdr);
    if (raw[EI_MAG0] != ELFMAG0 || raw[EI_MAG1] != ELFMAG1 || raw[EI_MAG2] != ELFMAG2 || raw[EI_MAG3] != ELFMAG3) {
        return false;
    }
    elfClass = static_cast<int>(raw[EI_CLASS]);
    elfMachine = static_cast<int>(ehdr.e_machine);
    return true;
}

#endif  // __linux__

/// dlopen 前置架构检查：宿主与 .so 架构不匹配时返回 false（避免 SIGILL）。
/// 非 Linux 或无法读取 ELF 时回退 true（不阻断，依赖 dlopen 自身报错）。
bool CheckLibArchCompatible(const std::string& libPath)
{
#ifdef __linux__
    int elfClass = 0;
    int elfMachine = 0;
    if (!ReadElfHeader(libPath, elfClass, elfMachine)) {
        WARNLOG("preflight: cannot read ELF header, fallback to dlopen: %s", libPath.c_str());
        return true;
    }

    const char* classStr = (elfClass == ELFCLASS64) ? "64-bit" : (elfClass == ELFCLASS32) ? "32-bit" : "unknown";
    INFOLOG("preflight: %s ELF=%s e_machine=%d (host=%s e_machine=%d)", libPath.c_str(), classStr, elfMachine,
            kHostArchName, kHostElfMachine);

    if (kHostElfMachine != 0 && elfMachine != kHostElfMachine) {
        ERRLOG("ARCH MISMATCH: library e_machine=%d but host=%s(%d), skip dlopen: %s", elfMachine, kHostArchName,
               kHostElfMachine, libPath.c_str());
        return false;
    }
#else
    (void)libPath;
#endif
    return true;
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

std::unique_ptr<ModelLoader> ModelLoader::Load(const std::string& modelDir, const std::string& catalogPath)
{
    fs::path dir(modelDir);
    fs::path jsonPath = dir / "model_info.json";

    // 1. 读取 model_info.json
    std::string rawContent;
    std::string readError;
    if (!ReadFileContent(jsonPath, rawContent, readError)) {
        ERRLOG("%s", readError.c_str());
        return nullptr;
    }

    // 2. 解析 JSON（捕获异常，避免跨 C ABI/.so 边界抛出导致 std::terminate）
    nlohmann::json modelJson;
    try {
        modelJson = nlohmann::json::parse(rawContent);
    } catch (const std::exception& e) {
        ERRLOG("invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return nullptr;
    }
    const std::string normalizedJson = modelJson.dump();

    // 3. 解析字段
    ParsedModelInfo parsed;
    std::string parseError;
    if (!parsed.Parse(modelJson, parseError)) {
        ERRLOG("%s", parseError.c_str());
        return nullptr;
    }

    auto loader = std::unique_ptr<ModelLoader>(new ModelLoader());

    // 4. modelName（model_info.json 的 name 规范化，稳定可读的展示名，不参与路由）+ metadata_digest（元数据哈希，区分版本）
    loader->m_modelName = NormalizePluginId(parsed.name);
    if (loader->m_modelName.empty()) {
        ERRLOG("model_info.json 的 name 规范化后为空，拒绝加载: dir=%s", modelDir.c_str());
        return nullptr;
    }
    loader->m_metadataDigest = ComputeMetadataDigest(normalizedJson);
    loader->m_modelInfoJson = normalizedJson;
    loader->m_pluginVersion = std::move(parsed.pluginVersion);
    loader->m_algorithms = std::move(parsed.algorithms);
    if (parsed.signature == "dcp_model_api_v1") {
        loader->m_abiKind = ModelLoader::AbiKind::kModelApiV1;
    } else if (parsed.signature == "cstr") {
        loader->m_abiKind = ModelLoader::AbiKind::kCstr;
        WARNLOG("模型使用已弃用 cstr ABI，请迁移到 dcp_model_api_v1");
    } else {
        loader->m_abiKind = ModelLoader::AbiKind::kStringRef;
        WARNLOG("模型使用已弃用 string_ref C++ ABI，请迁移到 dcp_model_api_v1");
    }
    loader->m_maxPayloadBytes = parsed.maxPayloadBytes;
    loader->m_maxResultBytes = parsed.maxResultBytes;
    loader->m_maxConcurrency = parsed.maxConcurrency;
    loader->m_maxQueueDepth = parsed.maxQueueDepth;

    INFOLOG("modelName=%s algorithms=%zu", loader->m_modelName.c_str(), loader->m_algorithms.size());

    // 5. catalog 匹配
    //    传入 catalog 路径时必须解析成功且命中，否则启动即失败--避免 catalogId=-1
    //    产出 route_key=model/-1 被 Worker 永久拒绝、RegistrationSession 后台无限重试。
    //    catalog 路径为空时跳过匹配（保留库的宽松契约，供单测与一次性执行使用）。
    if (!catalogPath.empty()) {
        BenchmarkCatalog catalog;
        if (!ParseBenchmarkCatalog(catalogPath, catalog)) {
            ERRLOG("Catalog 解析失败，拒绝启动: dir=%s catalog=%s", modelDir.c_str(), catalogPath.c_str());
            return nullptr;
        }
        loader->m_catalogId = MatchSingleModel(catalog, modelJson);
        if (loader->m_catalogId < 0) {
            ERRLOG("Catalog 未匹配 model_info.json，拒绝启动: dir=%s catalog=%s", modelDir.c_str(),
                   catalogPath.c_str());
            return nullptr;
        }
        INFOLOG("Catalog matched: modelName=%s -> id=%d", loader->m_modelName.c_str(), loader->m_catalogId);
    }

    // 6. 构建 .so 路径（用 fs::path 组合，避免手拼穿越）
    std::error_code pathError;
    fs::path pluginBaseDir = fs::canonical(dir, pathError);
    if (pathError)
        pluginBaseDir = fs::absolute(dir);

    if (parsed.libraryName.empty()) {
        ERRLOG("dynamic_link_lib_name is empty");
        return nullptr;
    }
    fs::path libPath = pluginBaseDir / "lib" / parsed.libraryName;
    std::string libPathStr = libPath.string();

    // 7. ld_library_path 注入：插件可声明额外的库搜索路径（相对插件根目录），
    // 在 dlopen 前注入 LD_LIBRARY_PATH，解决算法 .so 传递依赖（如嵌入式 Python）
    // 无法通过 RUNPATH 传导的问题。未声明则跳过，不影响其他插件。
    if (!parsed.ldLibraryPath.empty()) {
        fs::path extraLibPath = pluginBaseDir / parsed.ldLibraryPath;
        std::string extraLibPathStr = extraLibPath.string();
        const char* existing = getenv("LD_LIBRARY_PATH");
        std::string newPath = extraLibPathStr;
        if (existing && existing[0] != '\0') {
            newPath += ":";
            newPath += existing;
        }
        setenv("LD_LIBRARY_PATH", newPath.c_str(), 1);
        INFOLOG("ld_library_path injected: %s", extraLibPathStr.c_str());
    }

    // 8. preflight 架构检查 -> dlopen
    if (!fs::exists(libPath)) {
        ERRLOG("algorithm .so not found: %s", libPathStr.c_str());
        return nullptr;
    }
    if (!CheckLibArchCompatible(libPathStr)) {
        return nullptr;  // 架构不匹配，已记日志，避免 dlopen 触发 SIGILL
    }
    loader->m_dlHandle = dlopen(libPathStr.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!loader->m_dlHandle) {
        ERRLOG("dlopen failed: %s - %s", libPathStr.c_str(), dlerror());
        return nullptr;
    }

    // 9. dlsym
    if (parsed.calcFunctionName.empty()) {
        ERRLOG("calc_function_name not set");
        return nullptr;
    }
    loader->m_funcPtr = dlsym(loader->m_dlHandle, parsed.calcFunctionName.c_str());
    if (!loader->m_funcPtr) {
        ERRLOG("dlsym failed: %s - %s", parsed.calcFunctionName.c_str(), dlerror());
        return nullptr;
    }
    INFOLOG("dlsym OK: %s", parsed.calcFunctionName.c_str());

    if (loader->m_abiKind == ModelLoader::AbiKind::kModelApiV1) {
        const auto getApi = reinterpret_cast<DcpGetModelApiV1Function>(loader->m_funcPtr);
        try {
            loader->m_modelApi = getApi();
        } catch (...) {
            ERRLOG("DcpModelApiV1 获取器越过 C ABI 抛出异常");
            return nullptr;
        }
        if (loader->m_modelApi == nullptr || loader->m_modelApi->abi_version != DCP_MODEL_ABI_VERSION_1 ||
            loader->m_modelApi->struct_size < sizeof(DcpModelApiV1) || loader->m_modelApi->execute == nullptr ||
            loader->m_modelApi->free_result == nullptr || loader->m_modelApi->health_check == nullptr) {
            ERRLOG("DcpModelApiV1 函数表无效或版本不兼容");
            return nullptr;
        }
    }

    INFOLOG("init complete: modelName=%s algorithms=%zu catalogId=%d", loader->m_modelName.c_str(),
            loader->m_algorithms.size(), loader->m_catalogId);

    return loader;
}

int ModelLoader::Execute(const std::string& inputJson, std::string& outputJson)
{
    if (inputJson.size() > m_maxPayloadBytes) {
        return -3;
    }
    std::unique_lock<std::mutex> executionLock(m_executionMutex);
    if (m_activeExecutions >= m_maxConcurrency) {
        if (m_waitingExecutions >= m_maxQueueDepth) {
            return -2;
        }
        ++m_waitingExecutions;
        m_executionCondition.wait(executionLock, [this]() { return m_activeExecutions < m_maxConcurrency; });
        --m_waitingExecutions;
    }
    ++m_activeExecutions;
    executionLock.unlock();
    struct ExecutionGuard
    {
        ModelLoader* loader;
        ~ExecutionGuard()
        {
            std::lock_guard<std::mutex> lock(loader->m_executionMutex);
            --loader->m_activeExecutions;
            loader->m_executionCondition.notify_one();
        }
    } executionGuard{this};

    // 调用约定由 model_info.json 的 calc_func_signature 决定：
    //   - cstr:       int(const char*, char**)    -- 输出为 malloc 的 C 字符串，调用方 free
    //   - string_ref: int(const std::string&, std::string&)  -- 默认
    // 注意：string_ref 分支要求宿主二进制与算法 .so 使用相同的 std::string ABI
    //       （同 libstdc++ major），calc_func_signature 必须与 .so 实际符号一致，
    //       否则 reinterpret_cast 调用为未定义行为。
    try {
        if (m_abiKind == AbiKind::kModelApiV1) {
            uint8_t* rawOutput = nullptr;
            size_t outputSize = 0;
            const int returnCode = m_modelApi->execute(reinterpret_cast<const uint8_t*>(inputJson.data()),
                                                       inputJson.size(), &rawOutput, &outputSize);
            if (outputSize > 0 && rawOutput == nullptr) {
                return -5;
            }
            if (outputSize > m_maxResultBytes) {
                if (rawOutput != nullptr) {
                    m_modelApi->free_result(rawOutput, outputSize);
                }
                return -4;
            }
            if (returnCode == 0 && rawOutput != nullptr) {
                outputJson.assign(reinterpret_cast<const char*>(rawOutput), outputSize);
            }
            if (rawOutput != nullptr) {
                m_modelApi->free_result(rawOutput, outputSize);
            }
            return returnCode;
        }
        if (m_abiKind == AbiKind::kCstr) {
            char* rawOutput = nullptr;
            const int returnCode =
                reinterpret_cast<int (*)(const char*, char**)>(m_funcPtr)(inputJson.c_str(), &rawOutput);
            if (rawOutput) {
                if (returnCode == 0) {
                    outputJson.assign(rawOutput);
                }
                free(rawOutput);
            }
            if (outputJson.size() > m_maxResultBytes) {
                outputJson.clear();
                return -4;
            }
            return returnCode;
        }
        const int returnCode =
            reinterpret_cast<int (*)(const std::string&, std::string&)>(m_funcPtr)(inputJson, outputJson);
        if (outputJson.size() > m_maxResultBytes) {
            outputJson.clear();
            return -4;
        }
        return returnCode;
    } catch (const std::exception& error) {
        ERRLOG("旧模型 ABI 抛出异常: %s", error.what());
        outputJson.clear();
        return -5;
    } catch (...) {
        ERRLOG("旧模型 ABI 抛出未知异常");
        outputJson.clear();
        return -5;
    }
}

bool ModelLoader::IsHealthy() const
{
    if (m_abiKind != AbiKind::kModelApiV1) {
        return true;
    }
    try {
        return m_modelApi != nullptr && m_modelApi->health_check() == 0;
    } catch (const std::exception& error) {
        ERRLOG("模型健康检查异常: %s", error.what());
    } catch (...) {
        ERRLOG("模型健康检查发生未知异常");
    }
    return false;
}

}  // namespace dcp
