/** @file PluginProcessOptions.cpp
 * @brief 部署参数读取与内部启动策略校验。
 */

#include "PluginProcessOptions.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "PluginProcessMain.h"
#include "infra/config/YamlReader.h"
#include "infra/net/Endpoint.h"

namespace dcp::plugin {
namespace {
bool IsDirectoryName(std::string_view name)
{
    return !name.empty() && name != "." && name != ".." && name.size() <= kMaxPluginInstanceNameBytes &&
           std::all_of(name.begin(), name.end(), [](unsigned char value) {
               return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                      (value >= '0' && value <= '9') || value == '_' || value == '-' || value == '.';
           });
}

std::filesystem::path ResolvePluginDataDirectory(std::string_view component, std::string_view name, bool flatDefault)
{
    if (!IsDirectoryName(component)) {
        throw std::invalid_argument("插件组件名只能包含字母、数字、点、下划线和连字符，且不得为 . 或 ..");
    }
    if (!IsDirectoryName(name)) {
        throw std::invalid_argument(
            "插件实例名用于固定运行目录，只能包含字母、数字、点、下划线和连字符，且不得为 . 或 .."
        );
    }
    auto directory = std::filesystem::path("data/plugins") / component;
    // 默认声学实例沿用部署布局，自定义实例拥有独立数据目录。
    if (!flatDefault || name != component) {
        directory /= name;
    }
    return directory;
}
}  // namespace

struct PluginConfig::Impl
{
    explicit Impl(const std::filesystem::path& path)
        : reader(path)
    {
    }
    YamlReader reader;
};

struct PluginLaunchOptions::Settings
{
    std::string component;
    std::string endpoint;
    std::string platformEndpoint;
    std::string instanceName;
    log::LogConfig logging;
};

struct PluginLaunchAccess
{
    static PluginLaunchOptions Read(const YamlReader& reader, std::string_view component, PluginInstanceFields fields)
    {
        auto settings = std::make_shared<PluginLaunchOptions::Settings>();
        settings->component = component;
        settings->logging = log::LoadLogConfig(reader);
        reader.Fill("platform_endpoint", settings->platformEndpoint);
        if (fields == PluginInstanceFields::kRequired) {
            settings->endpoint = reader.Get<std::string>("endpoint");
            settings->instanceName = reader.Get<std::string>("instance_name");
            if (settings->instanceName.empty()) {
                throw std::invalid_argument("实例 YAML 必须指定非空 instance_name");
            }
        } else {
            reader.Fill("endpoint", settings->endpoint);
            reader.Fill("instance_name", settings->instanceName);
        }
        PluginLaunchOptions options;
        options.m_settings = std::move(settings);
        return options;
    }

    static const PluginLaunchOptions::Settings& Settings(const PluginLaunchOptions& options)
    {
        static const PluginLaunchOptions::Settings kDefaults;
        return options.m_settings ? *options.m_settings : kDefaults;
    }
};

PluginConfig::PluginConfig(const std::filesystem::path& path)
    : m_impl(std::make_unique<Impl>(path))
{
}

PluginConfig::~PluginConfig() = default;

bool PluginConfig::Contains(std::string_view key) const
{
    return m_impl->reader.Contains(key);
}

std::string PluginConfig::ReadString(std::string_view key) const
{
    return m_impl->reader.Get<std::string>(key);
}

std::int64_t PluginConfig::ReadInteger(std::string_view key) const
{
    return m_impl->reader.Get<std::int64_t>(key);
}

std::size_t PluginConfig::ReadCountOr(std::string_view key, std::size_t fallback) const
{
    return m_impl->reader.GetOr(key, fallback);
}

std::vector<std::string> PluginConfig::ReadStringList(std::string_view key) const
{
    return m_impl->reader.Get<std::vector<std::string>>(key);
}

PluginLaunchOptions ReadPluginLaunchOptions(
    const PluginConfig& configuration, std::string_view component, PluginInstanceFields fields
)
{
    return ReadPluginLaunchOptions(configuration.m_impl->reader, component, fields);
}

PluginLaunchOptions ReadPluginLaunchOptions(
    const YamlReader& reader, std::string_view component, PluginInstanceFields fields
)
{
    return PluginLaunchAccess::Read(reader, component, fields);
}

std::filesystem::path PluginDataDirectory(const PluginLaunchOptions& options)
{
    const auto& settings = PluginLaunchAccess::Settings(options);
    const std::string_view name = settings.instanceName.empty() ? settings.component : settings.instanceName;
    return ResolvePluginDataDirectory(settings.component, name, settings.component == "acoustic");
}

PluginProcessOptions MakePluginProcessOptions(const PluginLaunchOptions& launch)
{
    PluginProcessOptions options;
    const auto& settings = PluginLaunchAccess::Settings(launch);
    options.endpoint = settings.endpoint;
    options.platformEndpoint = settings.platformEndpoint;
    options.instanceName = settings.instanceName;
    options.adapter = launch.adapter;
    options.logging = settings.logging;
    options.descriptionInputs.insert(
        options.descriptionInputs.begin(), launch.descriptionInputs.begin(), launch.descriptionInputs.end()
    );
    options.maxRunning = launch.maxRunning;
    options.allowedThreads = launch.allowedThreads;
    if (launch.executionTimeout) {
        options.executionTimeout = *launch.executionTimeout;
    }
    if (!settings.component.empty()) {
        ConfigurePluginPaths(options, settings.component);
    }
    return options;
}

PluginProcessOptions ReadPluginProcessOptions(const YamlReader& reader)
{
    auto options = MakePluginProcessOptions(ReadPluginLaunchOptions(reader, ""));
    if (reader.Contains("enabled_operations")) {
        options.enabledOperations = reader.Get<std::vector<std::string>>("enabled_operations");
        if (options.enabledOperations.empty()) {
            throw std::invalid_argument("enabled_operations 显式配置必须为非空操作子集");
        }
    }
    return options;
}

void ConfigurePluginPaths(PluginProcessOptions& options, std::string_view component)
{
    ConfigurePluginPaths(options, component, component == "acoustic");
}

void ConfigurePluginPaths(PluginProcessOptions& options, std::string_view component, bool flatDefault)
{
    const std::string_view name = options.instanceName.empty() ? component : std::string_view(options.instanceName);
    options.payloadDirectory = ResolvePluginDataDirectory(component, name, flatDefault) / "cache";
    options.logFile = (std::filesystem::path("logs/plugins") / component / (std::string(name) + ".log")).string();
}

void ValidatePluginProcessOptions(const PluginProcessOptions& options)
{
    net::RequireFixed("plugin.endpoint", options.endpoint);
    if (!options.platformEndpoint.empty()) {
        net::RequireFixed("plugin.platform_endpoint", options.platformEndpoint);
    }
    if (options.instanceName.size() > kMaxPluginInstanceNameBytes ||
        !std::all_of(options.instanceName.begin(), options.instanceName.end(), [](unsigned char value) {
            return value >= 32 && value != 127;
        })) {
        throw std::invalid_argument("插件实例展示名超出长度或包含控制字符");
    }
    constexpr auto kMaxInteger = std::numeric_limits<int>::max();
    if (options.rpcThreads == 0 || options.rpcThreads > static_cast<std::size_t>(kMaxInteger)) {
        throw std::invalid_argument("插件 rpcThreads 必须在 1 至 int 最大值范围内");
    }
    if (options.allowedThreads == 0) {
        throw std::invalid_argument("插件 allowedThreads 必须为正数");
    }
    if (options.maxLiveSessions == 0 || options.maxLiveSessions > 65536) {
        throw std::invalid_argument("插件 maxLiveSessions 必须在 1 至 65536 范围内");
    }
    if (options.maxRetainedInputSize == 0 || options.maxCallInputSize == 0 ||
        options.maxCallInputSize > options.maxRetainedInputSize) {
        throw std::invalid_argument("插件 maxCallInputSize 与 maxRetainedInputSize 必须为正，且单次输入不得超过总额");
    }
    if (options.maxCallWindow == 0 || options.maxCallWindow > 1024) {
        throw std::invalid_argument("插件 maxCallWindow 必须在 1 至 1024 范围内");
    }
    if (options.payloadDirectory.empty()) {
        throw std::invalid_argument("插件 payloadDirectory 不得为空");
    }
    if (options.maxPayloadCacheSize == 0 || options.maxPayloadCacheSize > static_cast<std::size_t>(kMaxInteger)) {
        throw std::invalid_argument("插件 maxPayloadCacheSize 必须在 1 至 int 最大值范围内");
    }
    for (const auto& [field, duration] :
         {std::pair{"heartbeatInterval", options.heartbeatInterval},
          std::pair{"registrationTimeout", options.registrationTimeout},
          std::pair{"shutdownTimeout", options.shutdownTimeout}}) {
        if (duration.count() <= 0 || duration.count() > kMaxInteger) {
            throw std::invalid_argument(std::string("插件 ") + field + " 必须在 1 至 int 最大值毫秒范围内");
        }
    }
    if (options.executionTimeout.count() < 0 || options.executionTimeout.count() > kMaxInteger) {
        throw std::invalid_argument("插件 executionTimeout 必须在 0 至 int 最大值毫秒范围内");
    }
    if (options.registrationRetryBackoff.count() <= 0 || options.registrationRetryBackoff.count() > 30000) {
        throw std::invalid_argument("插件 registrationRetryBackoff 必须在 1 至 30000 毫秒范围内");
    }
    for (const auto& [field, limit] :
         {std::pair{"maxRunning", options.maxRunning}, std::pair{"maxInputSize", options.maxInputSize},
          std::pair{"maxResultSize", options.maxResultSize}}) {
        if (limit && (*limit == 0 || *limit > static_cast<std::size_t>(kMaxInteger))) {
            throw std::invalid_argument(std::string("插件 ") + field + " 容量覆盖必须在 1 至 int 最大值范围内");
        }
    }
}
}  // namespace dcp::plugin
