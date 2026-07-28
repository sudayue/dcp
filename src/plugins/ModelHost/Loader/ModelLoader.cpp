/**
 * @file ModelLoader.cpp
 * @brief 零框架依赖的模型加载器实现
 */

#include "ModelLoader.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <utility>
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

/**
 * @brief 解析模型包内路径并拒绝绝对路径、父目录穿越及符号链接越界
 * @param packageRoot 已存在的模型包根目录
 * @param relativePath model_info.json 声明的相对路径
 * @param resolvedPath 输出规范化后的真实路径
 * @param error 输出中文错误信息
 * @return 路径存在且位于模型包内时返回 true
 */
bool ResolveContainedPath(const fs::path& packageRoot, const fs::path& relativePath, fs::path& resolvedPath,
                          std::string& error)
{
    if (relativePath.empty() || relativePath.is_absolute()) {
        error = "模型包路径必须是非空相对路径: " + relativePath.string();
        return false;
    }
    for (const auto& pathComponent : relativePath) {
        if (pathComponent == "..") {
            error = "模型包路径禁止包含父目录组件: " + relativePath.string();
            return false;
        }
    }

    std::error_code filesystemError;
    const fs::path canonicalRoot = fs::canonical(packageRoot, filesystemError);
    if (filesystemError) {
        error = "无法解析模型包目录: " + packageRoot.string() + ": " + filesystemError.message();
        return false;
    }
    resolvedPath = fs::canonical(canonicalRoot / relativePath, filesystemError);
    if (filesystemError) {
        error = "无法解析模型包内路径: " + relativePath.string() + ": " + filesystemError.message();
        return false;
    }

    auto rootComponent = canonicalRoot.begin();
    auto candidateComponent = resolvedPath.begin();
    for (; rootComponent != canonicalRoot.end(); ++rootComponent, ++candidateComponent) {
        if (candidateComponent == resolvedPath.end() || *candidateComponent != *rootComponent) {
            error = "模型包路径越界: " + relativePath.string();
            return false;
        }
    }
    return true;
}

// ===== model_info.json 解析 =====

/**
 * @brief 提取模型字段的原始字符串
 * @param modelJson 模型元数据对象
 * @param key 字段名
 * @return 字符串原值；数组中的首个字符串；其他类型返回空串
 */
std::string ExtractRawField(const nlohmann::json& modelJson, const char* key)
{
    if (!modelJson.contains(key)) {
        return "";
    }
    const auto& value = modelJson[key];
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_array()) {
        for (const auto& element : value) {
            if (element.is_string()) {
                return element.get<std::string>();
            }
        }
    }
    return "";
}

struct ParsedModelInfo
{
    std::string name;
    std::string runtimeVersion;
    std::string libraryName;
    std::string calcFunctionName;
    std::string signature;
    std::string ldLibraryPath;
    ModelPackageInfo packageInfo;
    std::vector<std::string> algorithms;
    size_t maxPayloadBytes = 16 * 1024 * 1024;
    size_t maxResultBytes = 32 * 1024 * 1024;
    size_t maxConcurrency = 1;
    size_t maxQueueDepth = 64;

    /**
     * @brief 解析模型元数据及执行限制
     * @param modelJson 模型元数据对象
     * @param error 失败时写入中文错误信息
     * @return 解析成功时返回 true
     */
    bool Parse(const nlohmann::json& modelJson, std::string& error)
    {
        name = modelJson.value("name", "");
        if (name.empty()) {
            error = "model_info.json 缺少 name 字段";
            return false;
        }

        std::string version = modelJson.value("version", "1.0");
        if (!version.empty() && (version[0] == 'V' || version[0] == 'v')) {
            version = version.substr(1);
        }
        runtimeVersion = version;

        // 身份解析原始 6 字段（未规范化）：version 取 model_version，缺失时回退 version
        // （与历史 catalog 匹配契约一致）；规范化统一由 ModelRegistry 执行。
        packageInfo.name = name;
        packageInfo.identityVersion = ExtractRawField(modelJson, "model_version");
        if (packageInfo.identityVersion.empty()) {
            packageInfo.identityVersion = ExtractRawField(modelJson, "version");
        }
        packageInfo.functionType = ExtractRawField(modelJson, "function_type");
        packageInfo.theory = ExtractRawField(modelJson, "theory");
        packageInfo.institution = ExtractRawField(modelJson, "institution");
        packageInfo.operatingSystem = ExtractRawField(modelJson, "operating_system");

        // function[] 原样作为算法名；缺失/空则回退 [name]。
        // 算法名仅作插件侧"是否在册"校验，不参与 Master/Worker 路由（路由按 plugin_id），
        // 故无需构造可读/带命名空间的名称。
        if (modelJson.contains("function") && modelJson["function"].is_array()) {
            for (const auto& functionEntry : modelJson["function"]) {
                if (functionEntry.is_string())
                    algorithms.push_back(functionEntry.get<std::string>());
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

/**
 * @brief 读取完整二进制文件内容
 * @param path 文件路径
 * @param content 输出文件内容
 * @param error 失败时写入中文错误信息
 * @return 读取成功时返回 true
 */
bool ReadFileContent(const fs::path& path, std::string& content, std::string& error)
{
    std::ifstream fileStream(path, std::ios::ate | std::ios::binary);
    if (!fileStream.is_open()) {
        error = "无法打开文件: " + path.string();
        return false;
    }
    const std::ifstream::pos_type fileSize = fileStream.tellg();
    if (fileSize < 0) {
        error = "无法读取文件长度: " + path.string();
        return false;
    }
    content.resize(static_cast<size_t>(fileSize));
    fileStream.seekg(0);
    fileStream.read(content.data(), static_cast<std::streamsize>(content.size()));
    if (!fileStream && !content.empty()) {
        error = "读取文件内容失败: " + path.string();
        return false;
    }
    return true;
}

// ===== modelName（name 规范化：小写、非字母数字转 _、折叠并裁剪首尾下划线） =====

/**
 * @brief 将模型展示名规范化为小写下划线形式
 * @param name 原始模型名
 * @return 规范化后的展示名
 */
std::string NormalizeModelName(const std::string& name)
{
    std::string expanded;
    expanded.reserve(name.size());
    for (char character : name) {
        if (std::isalnum(static_cast<unsigned char>(character))) {
            expanded.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        } else {
            expanded.push_back('_');
        }
    }
    // 折叠连续下划线并裁剪首尾下划线（prevUnderscore 初值 true 用于裁剪前导）
    std::string result;
    result.reserve(expanded.size());
    bool prevUnderscore = true;
    for (char character : expanded) {
        if (character == '_') {
            if (!prevUnderscore) {
                result.push_back('_');
                prevUnderscore = true;
            }
        } else {
            result.push_back(character);
            prevUnderscore = false;
        }
    }
    return result;
}

// ===== metadataDigest（SHA256 前 16 字节） =====

/**
 * @brief 计算规范化模型元数据的截断 SHA256 摘要
 * @param normalizedJson 规范化 JSON
 * @return 32 位小写十六进制摘要
 */
std::string ComputeMetadataDigest(const std::string& normalizedJson)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(normalizedJson.data()), normalizedJson.size(), hash);

    std::string digestHex;
    digestHex.reserve(kMetadataDigestBytes * 2);
    char hexByteBuffer[3];
    for (int i = 0; i < kMetadataDigestBytes; ++i) {
        std::snprintf(hexByteBuffer, sizeof(hexByteBuffer), "%02x", hash[i]);
        digestHex.append(hexByteBuffer, 2);
    }
    return digestHex;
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
    const int fileDescriptor = ::open(libPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fileDescriptor < 0)
        return false;

    // 用 Elf64_Ehdr 而非 unsigned char[]：EI_CLASS 与 e_machine 偏移在 32/64 位
    // ELF 中一致，统一按 64 位读取即可；ARM 平台要求对齐（-Wcast-align）。
    Elf64_Ehdr elfHeader;
    const ssize_t bytesRead = ::read(fileDescriptor, &elfHeader, sizeof(elfHeader));
    ::close(fileDescriptor);
    if (bytesRead < static_cast<ssize_t>(sizeof(elfHeader)))
        return false;

    const auto* rawHeader = reinterpret_cast<const unsigned char*>(&elfHeader);
    if (rawHeader[EI_MAG0] != ELFMAG0 || rawHeader[EI_MAG1] != ELFMAG1 || rawHeader[EI_MAG2] != ELFMAG2 ||
        rawHeader[EI_MAG3] != ELFMAG3) {
        return false;
    }
    elfClass = static_cast<int>(rawHeader[EI_CLASS]);
    elfMachine = static_cast<int>(elfHeader.e_machine);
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
        WARNLOG("无法读取 ELF 头，回退到 dlopen 检查: %s", libPath.c_str());
        return true;
    }

    const char* classStr = (elfClass == ELFCLASS64) ? "64-bit" : (elfClass == ELFCLASS32) ? "32-bit" : "unknown";
    INFOLOG("preflight: %s ELF=%s e_machine=%d (host=%s e_machine=%d)", libPath.c_str(), classStr, elfMachine,
            kHostArchName, kHostElfMachine);

    if (kHostElfMachine != 0 && elfMachine != kHostElfMachine) {
        ERRLOG("算法库架构不兼容: library_machine=%d host=%s(%d) path=%s", elfMachine, kHostArchName, kHostElfMachine,
               libPath.c_str());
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

std::unique_ptr<ModelLoader> ModelLoader::Load(const std::string& modelDir)
{
    const fs::path modelDirectory(modelDir);
    const fs::path jsonPath = modelDirectory / "model_info.json";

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
    } catch (const std::exception& error) {
        ERRLOG("model_info.json 格式无效: path=%s error=%s", jsonPath.c_str(), error.what());
        return nullptr;
    }
    const std::string normalizedJson = modelJson.dump();

    // 3. 解析字段
    ParsedModelInfo parsed;
    std::string parseError;
    try {
        if (!parsed.Parse(modelJson, parseError)) {
            ERRLOG("模型信息解析失败: %s", parseError.c_str());
            return nullptr;
        }
    } catch (const nlohmann::json::exception& error) {
        ERRLOG("模型信息字段类型无效: %s", error.what());
        return nullptr;
    }

    auto loader = std::unique_ptr<ModelLoader>(new ModelLoader());

    // 4. modelName（model_info.json 的 name 规范化，稳定可读的展示名，不参与路由与身份匹配）
    //    + metadata_digest（元数据哈希，区分版本）
    loader->m_modelName = NormalizeModelName(parsed.name);
    if (loader->m_modelName.empty()) {
        ERRLOG("model_info.json 的 name 规范化后为空，拒绝加载: dir=%s", modelDir.c_str());
        return nullptr;
    }
    loader->m_metadataDigest = ComputeMetadataDigest(normalizedJson);
    loader->m_modelInfoJson = normalizedJson;
    loader->m_runtimeVersion = std::move(parsed.runtimeVersion);
    loader->m_packageInfo = std::move(parsed.packageInfo);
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

    // 5. 构建 .so 路径，并拒绝绝对路径、父目录穿越和符号链接越界。
    if (parsed.libraryName.empty()) {
        ERRLOG("dynamic_link_lib_name 不能为空");
        return nullptr;
    }
    fs::path libraryPath;
    std::string pathResolutionError;
    if (!ResolveContainedPath(modelDirectory / "lib", parsed.libraryName, libraryPath, pathResolutionError)) {
        ERRLOG("算法动态库路径无效: %s", pathResolutionError.c_str());
        return nullptr;
    }
    const std::string libraryPathString = libraryPath.string();

    // 6. glibc 在进程启动时缓存 LD_LIBRARY_PATH，运行期 setenv 无法可靠改变 dlopen 搜索路径。
    // 模型动态库必须使用 $ORIGIN 相对 RUNPATH 声明传递依赖，避免进程级环境污染和加载行为不确定。
    if (!parsed.ldLibraryPath.empty()) {
        ERRLOG("不支持运行期 ld_library_path，请为算法库配置基于 $ORIGIN 的 RUNPATH");
        return nullptr;
    }

    // 7. preflight 架构检查 -> dlopen
    if (!CheckLibArchCompatible(libraryPathString)) {
        return nullptr;  // 架构不匹配，已记日志，避免 dlopen 触发 SIGILL
    }
    loader->m_dlHandle = dlopen(libraryPathString.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!loader->m_dlHandle) {
        ERRLOG("dlopen 加载失败: path=%s error=%s", libraryPathString.c_str(), dlerror());
        return nullptr;
    }

    // 8. dlsym
    if (parsed.calcFunctionName.empty()) {
        ERRLOG("calc_function_name 不能为空");
        return nullptr;
    }
    loader->m_funcPtr = dlsym(loader->m_dlHandle, parsed.calcFunctionName.c_str());
    if (!loader->m_funcPtr) {
        ERRLOG("dlsym 查找函数失败: function=%s error=%s", parsed.calcFunctionName.c_str(), dlerror());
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

    INFOLOG("init complete: modelName=%s algorithms=%zu", loader->m_modelName.c_str(), loader->m_algorithms.size());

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
            struct ModelApiOutputGuard
            {
                const DcpModelApiV1* modelApi;
                uint8_t* output;
                size_t outputSize;
                ~ModelApiOutputGuard()
                {
                    if (output != nullptr) {
                        try {
                            modelApi->free_result(output, outputSize);
                        } catch (const std::exception& error) {
                            ERRLOG("模型结果释放函数越过 C ABI 抛出异常: %s", error.what());
                        } catch (...) {
                            ERRLOG("模型结果释放函数越过 C ABI 抛出未知异常");
                        }
                    }
                }
            } outputGuard{m_modelApi, rawOutput, outputSize};
            if (outputSize > 0 && rawOutput == nullptr) {
                return -5;
            }
            if (outputSize > m_maxResultBytes) {
                return -4;
            }
            if (returnCode == 0 && rawOutput != nullptr) {
                outputJson.assign(reinterpret_cast<const char*>(rawOutput), outputSize);
            }
            return returnCode;
        }
        if (m_abiKind == AbiKind::kCstr) {
            char* rawOutput = nullptr;
            const int returnCode =
                reinterpret_cast<int (*)(const char*, char**)>(m_funcPtr)(inputJson.c_str(), &rawOutput);
            const std::unique_ptr<char, decltype(&std::free)> outputGuard(rawOutput, &std::free);
            if (rawOutput) {
                if (returnCode == 0) {
                    outputJson.assign(rawOutput);
                }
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
