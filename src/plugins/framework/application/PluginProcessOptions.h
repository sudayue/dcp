/** @file PluginProcessOptions.h
 * @brief 具体插件进程向通用宿主提供的启动与资源配置。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "contracts/PluginRegistration.h"
#include "infra/log/LogConfig.h"

namespace dcp {
class YamlReader;
}

namespace dcp::plugin {

/** @brief 宿主内部装配策略；YAML 仅覆盖部署参数，容量和期限默认由代码或发布声明确定。 */
struct PluginProcessOptions
{
    /// 仅第一次启动尝试使用；入口读取环境后显式交付，重启不复用。
    std::optional<std::string> initialInstanceId;
    std::string listenEndpoint;
    std::string advertiseEndpoint;
    std::string platformEndpoint;
    std::string instanceName;
    log::LogConfig logging;
    std::string logFile;  ///< 进程日志路径，与 logging 一起交给正式服务入口；空值表示不创建文件 sink。
    std::size_t rpcThreads = 4;
    std::size_t allowedThreads = 1;
    std::chrono::milliseconds heartbeatInterval{5000};
    std::chrono::milliseconds registrationRetryBackoff{1000};
    std::chrono::milliseconds registrationTimeout{3000};
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};
    std::size_t maxLiveSessions = 64;
    std::size_t maxRetainedInputSize = 64 * 1024 * 1024;  ///< 所有根/子调用仍持有的输入总容量，单位字节。
    std::size_t maxCallInputSize = 64 * 1024 * 1024;  ///< 单次集合输入容量上限，单位字节。
    std::size_t maxCallWindow = 4;
    std::filesystem::path payloadDirectory = "data/cache";
    std::size_t maxPayloadCacheSize = 1024 * 1024 * 1024;  ///< 本地正文文件缓存容量上限，单位字节。
    /// 空列表表示启用完整定义；非空列表须为发布的有效非重复子集。
    std::vector<std::string> enabledOperations;
    /// 具体程序的操作资源合同，可低于完整发布总额；宿主按实例覆盖取更小值并登记实际能力。
    std::vector<EnabledOperation> operationLimits;
    /// 缺失表示继承发布声明；显式值仅能降低容量，maxQueued=0 表示不排队。
    std::optional<std::size_t> maxRunning;
    std::optional<std::size_t> maxQueued;
    std::optional<std::size_t> maxQueuedSize;  ///< 排队正文总容量上限，单位字节；与排队项数分开。
    std::optional<std::size_t> maxInputSize;   ///< 单次输入容量上限，单位字节。
    std::optional<std::size_t> maxResultSize;  ///< 单次结果容量上限，单位字节。
};

/** @brief 读取实例 YAML 的身份、地址、目录与操作选择。
 * @param reader 实例配置。
 * @param defaultPayloadDirectory 具体插件提供的默认临时载荷缓存目录，显式 YAML 路径优先。
 * @param defaultLogFile 具体插件提供的默认日志路径，显式 YAML 路径优先。
 * @throws std::invalid_argument 显式操作选择为空或 YAML 实例名为空。
 * @throws std::runtime_error 必需字段缺失或字段类型错误。
 * @note 机器并发由 Model 的原生 CLI 装配，不从 YAML 读取。
 * 心跳、期限、RPC 线程和会话、输入、结果、缓存、排队额度不能通过 YAML 覆盖。
 * 其他字段不读取；具体进程自行读取专属部署参数，最终配置由 PluginHostApp 接纳时校验。
 * 独立描述或检查命令在完成覆盖后自行调用 ValidatePluginProcessOptions。
 */
PluginProcessOptions ReadPluginProcessOptions(
    const YamlReader& reader, const std::filesystem::path& defaultPayloadDirectory = "data/cache",
    const std::string& defaultLogFile = {}
);

/** @brief 校验独立标量和固定端点；与发布容量的关系由宿主装配时验证。 */
void ValidatePluginProcessOptions(const PluginProcessOptions& options);

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H
