/**
 * @file HostExecutor.cpp
 * @brief Host 插件执行器实现
 */

#include "HostExecutor.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <openssl/sha.h>

#include <yaml-cpp/yaml.h>

#include "Log/Log.h"
#include "plugins/IPlugin.h"
#include "plugins/PluginConstants.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

constexpr int kContractDigestBytes = 16;

// ===== plugin.yaml 解析 =====

struct HostPackageData
{
    std::string pluginName;
    std::string pluginVersion;
    int protocolVersion = 0;
    std::string displayName;
    std::string library;
    std::string libraryPath;
    std::string pluginBaseDir;
    std::vector<std::string> algorithms;
    int defaultTimeoutMs = 30000;
    int maxResultSizeMb = 32;
    int maxConcurrency = 1;
    int maxQueueDepth = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::string calcFunctionName;
    CalcFuncSignature calcFuncSignature = CalcFuncSignature::kStringRef;
};

bool ParseHostPackage(const fs::path& packageDir, HostPackageData& data, std::string& error)
{
    const fs::path manifestPath = packageDir / "plugin.yaml";
    if (!fs::exists(manifestPath)) {
        error = "plugin.yaml 不存在: " + manifestPath.string();
        return false;
    }

    YAML::Node root;
    try {
        root = YAML::LoadFile(manifestPath.string());
    } catch (const std::exception& exceptionError) {
        error = "plugin.yaml 解析失败: " + std::string(exceptionError.what());
        return false;
    }

    auto requireString = [&](const char* key, std::string* out) -> bool {
        if (!root[key] || !root[key].IsScalar()) {
            error = std::string("plugin.yaml 缺少必填字段: ") + key;
            return false;
        }
        *out = root[key].as<std::string>();
        if (out->empty()) {
            error = std::string("plugin.yaml 字段为空: ") + key;
            return false;
        }
        return true;
    };

    if (!requireString("name", &data.pluginName)) {
        return false;
    }
    if (!requireString("plugin_version", &data.pluginVersion)) {
        return false;
    }
    if (!requireString("display_name", &data.displayName)) {
        return false;
    }
    if (!requireString("library", &data.library)) {
        return false;
    }

    if (!root["protocol_version"] || !root["protocol_version"].IsScalar()) {
        error = "plugin.yaml 缺少必填字段: protocol_version";
        return false;
    }
    try {
        data.protocolVersion = root["protocol_version"].as<int>();
    } catch (const YAML::Exception& exceptionError) {
        error = "protocol_version 转换失败: " + std::string(exceptionError.what());
        return false;
    }

    if (!root["algorithms"] || !root["algorithms"].IsSequence() || root["algorithms"].size() == 0) {
        error = "plugin.yaml 缺少必填字段: algorithms";
        return false;
    }
    try {
        for (const auto& node : root["algorithms"]) {
            const std::string algorithm = node.as<std::string>();
            if (!algorithm.empty()) {
                data.algorithms.push_back(algorithm);
            }
        }
    } catch (const YAML::Exception& exceptionError) {
        error = "algorithms 条目转换失败: " + std::string(exceptionError.what());
        return false;
    }
    std::sort(data.algorithms.begin(), data.algorithms.end());
    data.algorithms.erase(std::unique(data.algorithms.begin(), data.algorithms.end()), data.algorithms.end());

    if (root["default_timeout_ms"]) {
        try {
            data.defaultTimeoutMs = root["default_timeout_ms"].as<int>();
        } catch (const YAML::Exception&) {
        }
    }
    if (root["max_result_size_mb"]) {
        try {
            data.maxResultSizeMb = root["max_result_size_mb"].as<int>();
        } catch (const YAML::Exception&) {
        }
    }
    if (root["max_concurrency"]) {
        data.maxConcurrency = root["max_concurrency"].as<int>();
    }
    if (root["max_queue_depth"]) {
        data.maxQueueDepth = root["max_queue_depth"].as<int>();
    }
    if (root["max_payload_bytes"]) {
        data.maxPayloadBytes = root["max_payload_bytes"].as<std::size_t>();
    }
    if (data.maxConcurrency <= 0 || data.maxQueueDepth <= 0 || data.maxPayloadBytes == 0 ||
        data.maxResultSizeMb <= 0) {
        error = "插件执行资源限制必须大于 0";
        return false;
    }
    if (root["calc_function_name"] && root["calc_function_name"].IsScalar()) {
        data.calcFunctionName = root["calc_function_name"].as<std::string>();
    }
    if (root["calc_func_signature"] && root["calc_func_signature"].IsScalar()) {
        const std::string signature = root["calc_func_signature"].as<std::string>();
        if (signature == "cstr") {
            data.calcFuncSignature = CalcFuncSignature::kCstr;
        } else if (signature == "string_ref" || signature.empty()) {
            data.calcFuncSignature = CalcFuncSignature::kStringRef;
        } else {
            error = "不支持的 calc_func_signature: " + signature;
            return false;
        }
    }

    {
        std::error_code ec;
        data.pluginBaseDir = fs::canonical(packageDir, ec).string();
        if (ec) {
            data.pluginBaseDir = fs::absolute(packageDir).string();
        }
    }

    data.libraryPath = (packageDir / data.library).string();
    if (!fs::exists(data.libraryPath)) {
        error = "插件动态库不存在: " + data.libraryPath;
        return false;
    }

    return true;
}

std::string ComputeContractDigest(const HostPackageData& data, std::int64_t pluginId)
{
    const std::string routeKey = "host/" + std::to_string(pluginId);
    std::string canonical;
    canonical.append(data.pluginVersion);
    canonical.push_back('|');
    canonical.append(std::to_string(data.protocolVersion));
    canonical.push_back('|');
    canonical.append(routeKey);
    canonical.push_back('|');
    for (const auto& algorithm : data.algorithms) {
        canonical.append(algorithm);
        canonical.push_back(';');
    }
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(canonical.data()), canonical.size(), hash);
    char buf[3];
    std::string hex;
    hex.reserve(kContractDigestBytes * 2);
    for (int i = 0; i < kContractDigestBytes; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", hash[i]);
        hex.append(buf, 2);
    }
    return hex;
}

}  // namespace

// ===== Impl =====

struct HostExecutor::Impl
{
    PluginDescriptor descriptor;
    HostPackageData packageData;

    void* libraryHandle = nullptr;
    IPlugin* pluginInstance = nullptr;
    DestroyPluginFunc destroyFunction = nullptr;

    ~Impl()
    {
        if (pluginInstance != nullptr && destroyFunction != nullptr) {
            try {
                destroyFunction(pluginInstance);
            } catch (...) {
            }
        }
        if (libraryHandle != nullptr) {
            dlclose(libraryHandle);
        }
    }
};

HostExecutor::HostExecutor(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

HostExecutor::~HostExecutor() = default;

std::unique_ptr<HostExecutor> HostExecutor::Load(const fs::path& packageDir, PluginIdentityResolver* identities,
                                                 std::string& error)
{
    HostPackageData packageData;
    if (!ParseHostPackage(packageDir, packageData, error)) {
        return nullptr;
    }

    PluginIdentity identity;
    identity.kind = PluginKind::kHost;
    identity.name = packageData.pluginName;
    identity.packageVersion = packageData.pluginVersion;
    if (identities != nullptr) {
        const IdentityResolveResult identityResult =
            identities->Resolve(PluginKind::kHost, packageData.pluginName, packageData.pluginVersion);
        if (identityResult.status != IdentityResolveStatus::kFound || !identityResult.identity.has_value()) {
            error = "Host plugin_id 解析失败: " + identityResult.message;
            return nullptr;
        }
        identity = *identityResult.identity;
    }

    void* handle = dlopen(packageData.libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* loadError = dlerror();
        error = "dlopen 加载失败: path=" + packageData.libraryPath +
                " error=" + (loadError == nullptr ? "未知错误" : loadError);
        return nullptr;
    }

    auto createFunction = reinterpret_cast<CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (createFunction == nullptr) {
        error = "dlsym DCPCreatePlugin 失败: " + std::string(dlerror());
        dlclose(handle);
        return nullptr;
    }

    auto destroyFunction = reinterpret_cast<DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (destroyFunction == nullptr) {
        error = "dlsym DCPDestroyPlugin 失败: " + std::string(dlerror());
        dlclose(handle);
        return nullptr;
    }

    PluginManifest manifest;
    manifest.pluginVersion = packageData.pluginVersion;
    manifest.protocolVersion = packageData.protocolVersion;
    manifest.displayName = packageData.displayName;
    manifest.library = packageData.library;
    manifest.algorithms = packageData.algorithms;
    manifest.defaultTimeoutMs = packageData.defaultTimeoutMs;
    manifest.pluginBaseDir = packageData.pluginBaseDir;
    manifest.libraryPath = packageData.libraryPath;
    manifest.hasLibrary = true;
    manifest.maxResultSizeMb = packageData.maxResultSizeMb;
    manifest.maxConcurrency = packageData.maxConcurrency;
    manifest.maxQueueDepth = packageData.maxQueueDepth;
    manifest.maxPayloadBytes = packageData.maxPayloadBytes;
    manifest.calcFunctionName = packageData.calcFunctionName;
    manifest.calcFuncSignature = packageData.calcFuncSignature;

    IPlugin* pluginInstance = nullptr;
    try {
        pluginInstance = createFunction(&manifest);
    } catch (const std::exception& exceptionError) {
        error = "DCPCreatePlugin 抛出异常: " + std::string(exceptionError.what());
        dlclose(handle);
        return nullptr;
    } catch (...) {
        error = "DCPCreatePlugin 抛出未知异常";
        dlclose(handle);
        return nullptr;
    }
    if (pluginInstance == nullptr) {
        error = "DCPCreatePlugin 返回 nullptr";
        dlclose(handle);
        return nullptr;
    }

    int initReturnCode = -1;
    try {
        initReturnCode = pluginInstance->Initialize();
    } catch (const std::exception& exceptionError) {
        error = "插件 Initialize 抛出异常: " + std::string(exceptionError.what());
    } catch (...) {
        error = "插件 Initialize 抛出未知异常";
    }
    if (initReturnCode != 0) {
        if (error.empty()) {
            error = "插件 Initialize 失败: rc=" + std::to_string(initReturnCode);
        }
        try {
            destroyFunction(pluginInstance);
        } catch (...) {
        }
        dlclose(handle);
        return nullptr;
    }

    auto impl = std::make_unique<Impl>();
    impl->libraryHandle = handle;
    impl->pluginInstance = pluginInstance;
    impl->destroyFunction = destroyFunction;
    impl->packageData = std::move(packageData);

    impl->descriptor.identity = identity;
    impl->descriptor.contractDigest = ComputeContractDigest(impl->packageData, identity.pluginId);
    impl->descriptor.capabilities = impl->packageData.algorithms;

    INFOLOG("Host 插件加载完成: name=%s plugin_id=%lld capabilities=%zu", impl->packageData.pluginName.c_str(),
            static_cast<long long>(identity.pluginId), impl->packageData.algorithms.size());

    return std::unique_ptr<HostExecutor>(new HostExecutor(std::move(impl)));
}

const PluginDescriptor& HostExecutor::Descriptor() const noexcept
{
    return m_impl->descriptor;
}

PluginExecuteResult HostExecutor::Execute(std::string_view payloadJson)
{
    PluginExecuteResult result;

    if (payloadJson.size() > m_impl->packageData.maxPayloadBytes) {
        result.errorMessage = "请求载荷超过插件限制";
        return result;
    }

    if (m_impl->packageData.algorithms.empty()) {
        result.errorMessage = "插件未声明算法";
        return result;
    }

    ExecutionContext context;
    context.requestId = "exec-" + std::to_string(reinterpret_cast<std::uintptr_t>(this));
    context.algorithm = m_impl->packageData.algorithms.front();
    context.payloadJson = std::string(payloadJson);
    context.timeoutMs = m_impl->packageData.defaultTimeoutMs;

    ExecutionResult executionResult;
    int returnCode = 0;
    try {
        returnCode = m_impl->pluginInstance->Execute(context, &executionResult);
    } catch (const std::exception& exceptionError) {
        ERRLOG("插件执行异常: %s", exceptionError.what());
        result.errorMessage = "插件执行异常";
        return result;
    } catch (...) {
        ERRLOG("插件执行发生未知异常");
        result.errorMessage = "插件执行发生未知异常";
        return result;
    }

    if (returnCode != 0 && executionResult.code == 0) {
        executionResult.code = returnCode;
    }

    const std::size_t maxResultBytes =
        static_cast<std::size_t>(m_impl->packageData.maxResultSizeMb) * 1024 * 1024;
    if (executionResult.result.size() > maxResultBytes) {
        result.errorMessage = "插件结果超过大小限制";
        return result;
    }

    if (executionResult.code != 0) {
        result.errorMessage = executionResult.message.empty()
                                  ? "插件返回错误码 " + std::to_string(executionResult.code)
                                  : executionResult.message;
        return result;
    }

    result.success = true;
    result.resultJson = std::move(executionResult.result);
    return result;
}

bool HostExecutor::Healthy(std::string& errorMessage) const
{
    try {
        if (m_impl->pluginInstance->IsHealthy()) {
            return true;
        }
    } catch (const std::exception& exceptionError) {
        ERRLOG("插件健康检查异常: %s", exceptionError.what());
    } catch (...) {
        ERRLOG("插件健康检查发生未知异常");
    }
    errorMessage = "插件健康检查失败";
    return false;
}

int HostExecutor::ProtocolVersion() const noexcept
{
    return m_impl->packageData.protocolVersion;
}

const std::string& HostExecutor::PluginVersion() const noexcept
{
    return m_impl->packageData.pluginVersion;
}

int HostExecutor::MaxConcurrency() const noexcept
{
    return m_impl->packageData.maxConcurrency;
}

int HostExecutor::MaxQueueDepth() const noexcept
{
    return m_impl->packageData.maxQueueDepth;
}

std::size_t HostExecutor::MaxPayloadBytes() const noexcept
{
    return m_impl->packageData.maxPayloadBytes;
}

int HostExecutor::MaxResultSizeMb() const noexcept
{
    return m_impl->packageData.maxResultSizeMb;
}

int HostExecutor::DefaultTimeoutMs() const noexcept
{
    return m_impl->packageData.defaultTimeoutMs;
}

}  // namespace dcp::plugin
