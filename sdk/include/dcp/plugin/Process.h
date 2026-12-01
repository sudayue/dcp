#ifndef DCP_PLUGIN_PROCESS_H
#define DCP_PLUGIN_PROCESS_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "Plugin.h"

namespace dcp::plugin {
/** @brief 为每次干净启动创建插件实体；资源仍由实体 InitializeResources 初始化。 */
using PluginCreator = std::function<std::unique_ptr<Plugin>(std::string& error)>;

enum class PluginCommandMode
{
    kServe,
    kInspect,
    kDescribeConfig,
    kVerify
};

enum class PluginInstanceFields
{
    kRequired,
    kOptional
};

/** @brief 插件选择的实例配置和算法资源策略，供 SDK 启动或诊断。 */
struct PluginLaunchOptions
{
    std::string adapter;                                   ///< 运维描述中的适配类型。
    std::vector<std::filesystem::path> descriptionInputs;  ///< 插件读取的附加描述输入。
    std::optional<std::size_t> maxRunning;                 ///< 缺失时使用发布额度。
    std::optional<std::chrono::milliseconds> executionTimeout;
    std::size_t allowedThreads = 1;  ///< 传给算法执行上下文的线程额度。

private:
    friend struct PluginLaunchAccess;
    struct Settings;
    std::shared_ptr<const Settings> m_settings;
};

/** @brief 一次加载的插件配置快照。读取、类型及空值检查由 SDK 完成。 */
class PluginConfig final
{
public:
    explicit PluginConfig(const std::filesystem::path& path);
    ~PluginConfig();
    PluginConfig(const PluginConfig&) = delete;
    PluginConfig& operator=(const PluginConfig&) = delete;

    /** @brief 判断配置键是否出现，包括显式空值。 */
    bool Contains(std::string_view key) const;
    std::string ReadString(std::string_view key) const;
    std::int64_t ReadInteger(std::string_view key) const;
    std::size_t ReadCountOr(std::string_view key, std::size_t fallback) const;
    std::vector<std::string> ReadStringList(std::string_view key) const;

private:
    friend PluginLaunchOptions ReadPluginLaunchOptions(const PluginConfig&, std::string_view, PluginInstanceFields);
    struct Impl;
    std::unique_ptr<const Impl> m_impl;
};

/** @brief 从同一份插件配置快照读取端点、实例名和日志选择。
 * fields 为 kRequired 时，缺少端点或实例名会抛异常。kOptional 用于允许缺省的诊断入口。
 */
PluginLaunchOptions ReadPluginLaunchOptions(
    const PluginConfig& reader, std::string_view component,
    PluginInstanceFields fields = PluginInstanceFields::kRequired
);

/** @brief 返回相对安装根的实例专属数据目录。非法组件或实例名会抛异常。 */
std::filesystem::path PluginDataDirectory(const PluginLaunchOptions& options);

/** @brief 本次 CLI 选择与实际读取的描述输入；仅在入口回调内借用。 */
class PluginCommand final
{
public:
    PluginCommandMode mode = PluginCommandMode::kServe;
    std::string config;
    std::vector<std::string> descriptionInputs;
    /** @brief 记录静态身份来源，供配置描述失败后的缓存判定。 */
    void TrackIdentityInput();

private:
    friend int RunPluginMain(int, char**, std::string_view, const std::function<int(PluginCommand&)>&);
    friend int RunPluginProcess(PluginLaunchOptions, PluginCreator, const PluginCommand*);
    struct Session;
    Session* m_session = nullptr;
};

/** @brief 解析公共 config/inspect/describe_config/verify 参数，统一受管进程、失败诊断和退出记录。
 * handler 读取插件业务配置并执行所选模式；诊断模式不建立受管运行会话。
 * 具体插件保留 inspect 的配置规则及业务诊断内容。返回 handler 退出码，异常返回 1。
 */
int RunPluginMain(int argc, char** argv, std::string_view component, const std::function<int(PluginCommand&)>& handler);

/** @brief 正式服务统一传输预算、信号、启动回滚和退出保障；command 从入口回调传入。
 * 返回 0 为正常退出、1 为启动失败、2 为运行故障；清理超期由退出保障失败退出。
 * command 为空适用于无受管会话的前台集成测试。
 */
int RunPluginProcess(PluginLaunchOptions options, PluginCreator creator, const PluginCommand* command = nullptr);

/** @brief 从发布与实例选择派生作者资源配置，不创建运行代次或输入信用。 */
PluginExecutionConfig PreparePluginExecution(const Plugin& plugin, const PluginLaunchOptions& options);
/** @brief 校验发布与实例关系并生成描述，不创建运行资源或虚构实例 ID。
 * fields 为 kRequired 时还校验正式监听端点。kOptional 保留允许省略实例地址的诊断入口。
 */
nlohmann::json DescribePluginConfiguration(
    const Plugin& plugin, const PluginLaunchOptions& options,
    PluginInstanceFields fields = PluginInstanceFields::kRequired
);
/** @brief 静态目录确认的实现身份；不含发布版本、实时实例或调度状态。 */
struct PluginIdentity
{
    std::string pluginId;
    std::string displayName;   ///< 可选运维元数据，原值保留；缺失为空字符串。
    std::string functionType;  ///< Model 的规范类型；其它 adapter 为空。
    std::string modelId;       ///< Model 的权威目录 ID；其它 adapter 为空。
};

/** @brief 校验内置插件身份并返回展示名；失败返回空并填写诊断。 */
std::optional<std::string> FindBuiltinDisplayName(std::string_view pluginId, std::string& error);
/** @brief 按模型元数据确认唯一身份；失败返回空并填写诊断。 */
std::optional<PluginIdentity> FindModelIdentity(
    std::string_view functionType, std::string_view externalName, std::string& error
);
/** @brief 在诊断输出中附上本进程的构建兼容摘要。 */
void AddPluginRuntimeCompatibility(nlohmann::json& description);
}  // namespace dcp::plugin

namespace dcp {
/** @brief 从模型类型和目录 ID 生成规范身份，供核验包的可选身份声明。 */
std::optional<std::string> MakeModelPluginId(std::string_view functionType, std::string_view modelId);
/** @brief 校验模型目录使用的小写类型，供包解析和静态查询复用。 */
bool IsValidModelFunctionType(std::string_view type);
}  // namespace dcp

#endif
