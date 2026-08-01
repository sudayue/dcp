/**
 * @file ModelExecutor.cpp
 * @brief 模型插件执行器实现
 */

#include "ModelExecutor.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef __linux__
#include <elf.h>
#endif

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#include "Log/Log.h"
#include "plugins/sdk/DcpModelApi.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

constexpr int kMetadataDigestBytes = 16;

// ===== model_info.json 解析 =====

struct ModelPackageData
{
    std::string modelName;
    std::string metadataDigest;
    std::string runtimeVersion;
    std::string modelInfoJson;
    std::string name;
    std::string packageVersion;
    std::vector<std::string> algorithms;
    std::string libraryName;
    std::string calculationFunctionName;
    std::string calculationFunctionSignature;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 32 * 1024 * 1024;
    std::size_t maxConcurrency = 1;
    std::size_t maxQueueDepth = 64;
};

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
    content.resize(static_cast<std::size_t>(fileSize));
    fileStream.seekg(0);
    fileStream.read(content.data(), static_cast<std::streamsize>(content.size()));
    if (!fileStream && !content.empty()) {
        error = "读取文件内容失败: " + path.string();
        return false;
    }
    return true;
}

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
    std::string result;
    result.reserve(expanded.size());
    bool previousWasUnderscore = true;
    for (char character : expanded) {
        if (character == '_') {
            if (!previousWasUnderscore) {
                result.push_back('_');
                previousWasUnderscore = true;
            }
        } else {
            result.push_back(character);
            previousWasUnderscore = false;
        }
    }
    return result;
}

std::string ComputeMetadataDigest(const std::string& normalizedJson)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    SHA256(reinterpret_cast<const unsigned char*>(normalizedJson.data()), normalizedJson.size(), hash.data());
    std::string digestHex;
    digestHex.reserve(kMetadataDigestBytes * 2);
    std::array<char, 3> hexByteBuffer{};
    for (int i = 0; i < kMetadataDigestBytes; ++i) {
        std::snprintf(hexByteBuffer.data(), hexByteBuffer.size(), "%02x", hash[static_cast<std::size_t>(i)]);
        digestHex.append(hexByteBuffer.data(), 2);
    }
    return digestHex;
}

bool ParseModelPackage(const fs::path& packageDir, ModelPackageData& data, std::string& error)
{
    const fs::path jsonPath = packageDir / "model_info.json";
    std::string rawContent;
    if (!ReadFileContent(jsonPath, rawContent, error)) {
        return false;
    }

    try {
        const nlohmann::json modelJson = nlohmann::json::parse(rawContent);
        const std::string normalizedJson = modelJson.dump();

        const std::string name = modelJson.value("name", "");
        if (name.empty()) {
            error = "model_info.json 缺少 name 字段";
            return false;
        }
        data.modelName = NormalizeModelName(name);
        if (data.modelName.empty()) {
            error = "model_info.json 的 name 规范化后为空";
            return false;
        }
        data.name = name;

        data.runtimeVersion = modelJson.value("version", "1.0");
        if (!data.runtimeVersion.empty() &&
            (data.runtimeVersion.front() == 'V' || data.runtimeVersion.front() == 'v')) {
            data.runtimeVersion.erase(0, 1);
        }

        data.packageVersion = ExtractRawField(modelJson, "model_version");
        if (data.packageVersion.empty()) {
            data.packageVersion = ExtractRawField(modelJson, "version");
        }

        if (modelJson.contains("function") && modelJson["function"].is_array()) {
            for (const auto& functionEntry : modelJson["function"]) {
                if (functionEntry.is_string()) {
                    data.algorithms.push_back(functionEntry.get<std::string>());
                }
            }
        }
        if (data.algorithms.empty()) {
            data.algorithms.push_back(name);
        }
        std::sort(data.algorithms.begin(), data.algorithms.end());
        data.algorithms.erase(std::unique(data.algorithms.begin(), data.algorithms.end()), data.algorithms.end());

        data.libraryName = modelJson.value("dynamic_link_lib_name", "");
        if (data.libraryName.empty()) {
            error = "dynamic_link_lib_name 不能为空";
            return false;
        }
        data.calculationFunctionName = modelJson.value("calc_function_name", "");
        if (data.calculationFunctionName.empty()) {
            error = "calc_function_name 不能为空";
            return false;
        }
        if (!modelJson.value("ld_library_path", "").empty()) {
            error = "不支持运行期 ld_library_path，请为算法库配置基于 $ORIGIN 的 RUNPATH";
            return false;
        }

        data.calculationFunctionSignature = modelJson.value("calc_func_signature", "string_ref");
        if (data.calculationFunctionSignature != "string_ref" && data.calculationFunctionSignature != "cstr" &&
            data.calculationFunctionSignature != "dcp_model_api_v1") {
            error = "不支持的 calc_func_signature: " + data.calculationFunctionSignature;
            return false;
        }

        const auto readPositiveSize = [&modelJson, &error](const char* key, std::size_t defaultValue) {
            const auto value = modelJson.value<std::int64_t>(key, static_cast<std::int64_t>(defaultValue));
            if (value <= 0) {
                error = std::string(key) + " 必须大于 0";
                return std::size_t{0};
            }
            return static_cast<std::size_t>(value);
        };
        data.maxPayloadBytes = readPositiveSize("max_payload_bytes", data.maxPayloadBytes);
        data.maxResultBytes = readPositiveSize("max_result_bytes", data.maxResultBytes);
        data.maxConcurrency = readPositiveSize("max_concurrency", data.maxConcurrency);
        data.maxQueueDepth = readPositiveSize("max_queue_depth", data.maxQueueDepth);
        if (!error.empty()) {
            return false;
        }

        data.modelInfoJson = normalizedJson;
        data.metadataDigest = ComputeMetadataDigest(normalizedJson);
        return true;
    } catch (const nlohmann::json::parse_error& parseError) {
        error = "model_info.json 格式无效: path=" + jsonPath.string() + " error=" + parseError.what();
        return false;
    } catch (const nlohmann::json::exception& fieldError) {
        error = "模型信息字段类型无效: " + std::string(fieldError.what());
        return false;
    } catch (const std::exception& unexpectedError) {
        error = "模型信息解析异常: " + std::string(unexpectedError.what());
        return false;
    }
}

// ===== 动态库路径校验与加载 =====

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

#ifdef __linux__
#if defined(__x86_64__)
constexpr int kHostElfMachine = EM_X86_64;
constexpr int kHostElfClass = ELFCLASS64;
constexpr const char* kHostArchitectureName = "x86_64";
#elif defined(__aarch64__)
constexpr int kHostElfMachine = EM_AARCH64;
constexpr int kHostElfClass = ELFCLASS64;
constexpr const char* kHostArchitectureName = "aarch64";
#else
constexpr int kHostElfMachine = 0;
constexpr int kHostElfClass = 0;
constexpr const char* kHostArchitectureName = "unknown";
#endif

bool ReadElfHeader(const std::string& libraryPath, int& elfClass, int& elfMachine)
{
    const int fileDescriptor = ::open(libraryPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fileDescriptor < 0) {
        return false;
    }
    Elf64_Ehdr elfHeader;
    const ssize_t bytesRead = ::read(fileDescriptor, &elfHeader, sizeof(elfHeader));
    ::close(fileDescriptor);
    if (bytesRead < static_cast<ssize_t>(sizeof(elfHeader))) {
        return false;
    }
    const auto* rawHeader = reinterpret_cast<const unsigned char*>(&elfHeader);
    if (rawHeader[EI_MAG0] != ELFMAG0 || rawHeader[EI_MAG1] != ELFMAG1 || rawHeader[EI_MAG2] != ELFMAG2 ||
        rawHeader[EI_MAG3] != ELFMAG3) {
        return false;
    }
    elfClass = static_cast<int>(rawHeader[EI_CLASS]);
    elfMachine = static_cast<int>(elfHeader.e_machine);
    return true;
}
#endif

bool CheckLibraryArchitecture(const std::string& libraryPath, std::string& error)
{
#ifdef __linux__
    int elfClass = 0;
    int elfMachine = 0;
    if (!ReadElfHeader(libraryPath, elfClass, elfMachine)) {
        return true;
    }
    if ((kHostElfClass != 0 && elfClass != kHostElfClass) ||
        (kHostElfMachine != 0 && elfMachine != kHostElfMachine)) {
        error = "算法库架构不兼容: library_class=" + std::to_string(elfClass) +
                " library_machine=" + std::to_string(elfMachine) + " host=" + kHostArchitectureName + "(" +
                std::to_string(kHostElfMachine) + ") path=" + libraryPath;
        return false;
    }
#else
    (void)libraryPath;
    (void)error;
#endif
    return true;
}

// ===== ABI 调用 =====

enum class AbiKind
{
    kStringRef,
    kCstr,
    kModelApiV1,
};

}  // namespace

// ===== Impl =====

struct ModelExecutor::Impl
{
    PluginDescriptor descriptor;
    ModelPackageData packageData;

    void* libraryHandle = nullptr;
    void* functionSymbol = nullptr;
    AbiKind abiKind = AbiKind::kStringRef;
    const ::DcpModelApiV1* modelApi = nullptr;

    ~Impl()
    {
        if (libraryHandle != nullptr) {
            dlclose(libraryHandle);
        }
    }
};

ModelExecutor::ModelExecutor(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

ModelExecutor::~ModelExecutor() = default;

std::unique_ptr<ModelExecutor> ModelExecutor::Load(const fs::path& packageDir, PluginIdentityResolver* identities,
                                                   std::string& error)
{
    ModelPackageData packageData;
    if (!ParseModelPackage(packageDir, packageData, error)) {
        return nullptr;
    }

    PluginIdentity identity;
    identity.kind = PluginKind::kModel;
    identity.name = packageData.name;
    identity.packageVersion = packageData.packageVersion;
    if (identities != nullptr) {
        std::string queryVersion = packageData.packageVersion;
        if (!queryVersion.empty() && (queryVersion.front() == 'V' || queryVersion.front() == 'v')) {
            queryVersion.erase(0, 1);
        }
        const IdentityResolveResult identityResult =
            identities->Resolve(PluginKind::kModel, packageData.name, queryVersion);
        if (identityResult.status != IdentityResolveStatus::kFound || !identityResult.identity.has_value()) {
            error = "模型 plugin_id 解析失败: " + identityResult.message;
            return nullptr;
        }
        identity = *identityResult.identity;
    }

    const fs::path libraryDir = packageDir / "lib";
    fs::path libraryPath;
    if (!ResolveContainedPath(libraryDir, packageData.libraryName, libraryPath, error)) {
        error = "算法动态库路径无效: " + error;
        return nullptr;
    }
    const std::string libraryPathString = libraryPath.string();
    if (!CheckLibraryArchitecture(libraryPathString, error)) {
        return nullptr;
    }

    void* handle = dlopen(libraryPathString.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* loadError = dlerror();
        error = "dlopen 加载失败: path=" + libraryPathString +
                " error=" + (loadError == nullptr ? "未知错误" : loadError);
        return nullptr;
    }

    dlerror();
    void* symbol = dlsym(handle, packageData.calculationFunctionName.c_str());
    const char* symbolError = dlerror();
    if (symbolError != nullptr) {
        error = "dlsym 查找函数失败: function=" + packageData.calculationFunctionName + " error=" + symbolError;
        dlclose(handle);
        return nullptr;
    }

    auto impl = std::make_unique<Impl>();
    impl->libraryHandle = handle;
    impl->functionSymbol = symbol;
    impl->packageData = std::move(packageData);

    if (impl->packageData.calculationFunctionSignature == "dcp_model_api_v1") {
        impl->abiKind = AbiKind::kModelApiV1;
    } else if (impl->packageData.calculationFunctionSignature == "cstr") {
        impl->abiKind = AbiKind::kCstr;
    }

    if (impl->abiKind == AbiKind::kModelApiV1) {
        const auto getApi = reinterpret_cast<DcpGetModelApiV1Function>(impl->functionSymbol);
        try {
            impl->modelApi = getApi();
        } catch (...) {
            error = "DcpModelApiV1 获取器越过 C ABI 抛出异常";
            impl->libraryHandle = nullptr;
            return nullptr;
        }
        if (impl->modelApi == nullptr || impl->modelApi->abi_version != DCP_MODEL_ABI_VERSION_1 ||
            impl->modelApi->struct_size < sizeof(DcpModelApiV1) || impl->modelApi->execute == nullptr ||
            impl->modelApi->free_result == nullptr || impl->modelApi->health_check == nullptr) {
            error = "DcpModelApiV1 函数表无效或版本不兼容";
            impl->libraryHandle = nullptr;
            return nullptr;
        }
    } else if (impl->abiKind == AbiKind::kCstr) {
        WARNLOG("模型使用已弃用 cstr ABI，请迁移到 dcp_model_api_v1");
    } else {
        WARNLOG("模型使用已弃用 string_ref C++ ABI，请迁移到 dcp_model_api_v1");
    }

    impl->descriptor.identity = identity;
    impl->descriptor.contractDigest = impl->packageData.metadataDigest;
    impl->descriptor.modelInfoJson = impl->packageData.modelInfoJson;
    impl->descriptor.capabilities = impl->packageData.algorithms;

    INFOLOG("模型加载完成: modelName=%s plugin_id=%lld algorithms=%zu ABI=%s",
            impl->packageData.modelName.c_str(), static_cast<long long>(identity.pluginId),
            impl->packageData.algorithms.size(), impl->packageData.calculationFunctionSignature.c_str());

    return std::unique_ptr<ModelExecutor>(new ModelExecutor(std::move(impl)));
}

const PluginDescriptor& ModelExecutor::Descriptor() const noexcept
{
    return m_impl->descriptor;
}

PluginExecuteResult ModelExecutor::Execute(std::string_view payloadJson)
{
    PluginExecuteResult result;
    const std::string inputJson(payloadJson);

    if (inputJson.size() > m_impl->packageData.maxPayloadBytes) {
        result.errorMessage = "请求载荷超过插件限制";
        return result;
    }

    std::string outputJson;
    int returnCode = 0;
    try {
        if (m_impl->abiKind == AbiKind::kModelApiV1) {
            std::uint8_t* rawOutput = nullptr;
            std::size_t outputSize = 0;
            returnCode = m_impl->modelApi->execute(reinterpret_cast<const std::uint8_t*>(inputJson.data()),
                                                   inputJson.size(), &rawOutput, &outputSize);
            struct ModelApiOutputGuard
            {
                const DcpModelApiV1* api;
                std::uint8_t* output;
                std::size_t size;
                ~ModelApiOutputGuard()
                {
                    if (output != nullptr) {
                        try {
                            api->free_result(output, size);
                        } catch (...) {
                        }
                    }
                }
            } outputGuard{m_impl->modelApi, rawOutput, outputSize};
            if (outputSize > 0 && rawOutput == nullptr) {
                result.errorMessage = "模型返回了无效的输出指针";
                return result;
            }
            if (outputSize > m_impl->packageData.maxResultBytes) {
                result.errorMessage = "模型结果超过大小限制";
                return result;
            }
            if (returnCode == 0 && rawOutput != nullptr) {
                outputJson.assign(reinterpret_cast<const char*>(rawOutput), outputSize);
            }
        } else if (m_impl->abiKind == AbiKind::kCstr) {
            char* rawOutput = nullptr;
            returnCode =
                reinterpret_cast<int (*)(const char*, char**)>(m_impl->functionSymbol)(inputJson.c_str(), &rawOutput);
            const std::unique_ptr<char, decltype(&std::free)> outputGuard(rawOutput, &std::free);
            if (rawOutput != nullptr && returnCode == 0) {
                outputJson.assign(rawOutput);
            }
            if (outputJson.size() > m_impl->packageData.maxResultBytes) {
                result.errorMessage = "模型结果超过大小限制";
                return result;
            }
        } else {
            returnCode = reinterpret_cast<int (*)(const std::string&, std::string&)>(m_impl->functionSymbol)(
                inputJson, outputJson);
            if (outputJson.size() > m_impl->packageData.maxResultBytes) {
                result.errorMessage = "模型结果超过大小限制";
                return result;
            }
        }
    } catch (const std::exception& exceptionError) {
        ERRLOG("模型 ABI 抛出异常: %s", exceptionError.what());
        result.errorMessage = "模型执行异常";
        return result;
    } catch (...) {
        ERRLOG("模型 ABI 抛出未知异常");
        result.errorMessage = "模型执行发生未知异常";
        return result;
    }

    if (returnCode != 0) {
        result.errorMessage = "算法返回错误码 " + std::to_string(returnCode);
        return result;
    }

    result.success = true;
    result.resultJson = std::move(outputJson);
    return result;
}

bool ModelExecutor::Healthy(std::string& errorMessage) const
{
    if (m_impl->abiKind != AbiKind::kModelApiV1) {
        return true;
    }
    try {
        if (m_impl->modelApi != nullptr && m_impl->modelApi->health_check() == 0) {
            return true;
        }
    } catch (const std::exception& exceptionError) {
        ERRLOG("模型健康检查异常: %s", exceptionError.what());
    } catch (...) {
        ERRLOG("模型健康检查发生未知异常");
    }
    errorMessage = "模型健康检查失败";
    return false;
}

const std::string& ModelExecutor::RuntimeVersion() const noexcept
{
    return m_impl->packageData.runtimeVersion;
}

const std::string& ModelExecutor::ModelName() const noexcept
{
    return m_impl->packageData.modelName;
}

std::size_t ModelExecutor::MaxPayloadBytes() const noexcept
{
    return m_impl->packageData.maxPayloadBytes;
}

std::size_t ModelExecutor::MaxConcurrency() const noexcept
{
    return m_impl->packageData.maxConcurrency;
}

std::size_t ModelExecutor::MaxQueueDepth() const noexcept
{
    return m_impl->packageData.maxQueueDepth;
}

}  // namespace dcp::plugin
