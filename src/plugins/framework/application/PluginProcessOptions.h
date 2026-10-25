/** @file PluginProcessOptions.h
 * @brief 具体插件进程向通用宿主提供的启动与资源配置。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "contracts/PluginRegistration.h"
#include "infra/log/LogConfig.h"

namespace dcp {
class YamlReader;
namespace memory {
class MemoryBudget;
}
}  // namespace dcp

namespace dcp::plugin {

/** @brief 宿主启动参数与装配策略；进程 H/M 支持部署覆盖，其余容量和期限由代码或发布声明确定。 */
struct PluginProcessOptions
{
    /// 进程 H/M 默认 4096/3072 MiB；workingMemoryBytes 是每次执行固定预留的 W，不能逐请求改写。
    std::size_t memoryMaxBytes = 4096ULL * 1024 * 1024;
    std::size_t managedMemoryBytes = 3072ULL * 1024 * 1024;
    std::size_t workingMemoryBytes = 0;
    bool workingMemoryIncludesInputAndResult = false;
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
    std::string endpoint;  ///< 同时用于 RPC 监听及向本机 Platform 登记，必须是可访问的固定地址。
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

/** @brief 读取实例 YAML 的进程 H/M、身份、地址与操作选择。
 * @param reader 实例配置。
 * @throws std::invalid_argument 显式操作选择为空或 YAML 实例名为空。
 * @throws std::runtime_error 必需字段缺失或字段类型错误。
 * @note max_running 由具体进程从同一份 YAML 快照读取，公共读取器不定义并发策略。
 * 心跳、期限、RPC 线程和会话、输入、结果、缓存、排队额度及运行路径不能通过 YAML 覆盖。
 * 其他字段不读取；具体进程自行读取专属部署参数，最终配置由 PluginHostApp 接纳时校验。
 * 独立描述或检查命令在完成覆盖后自行调用 ValidatePluginProcessOptions。
 */
PluginProcessOptions ReadPluginProcessOptions(const YamlReader& reader);

/** @brief 按程序组件和实例名固定缓存、日志路径，均相对安装根工作目录。
 * 默认声学实例的缓存固定为 data/plugins/acoustic/cache；自定义实例保持独立数据目录。
 * @param options 启动参数；空实例名使用组件名选择路径，不改写展示身份。
 * @param component 程序确定的组件目录名。
 * @throws std::invalid_argument 实例名不是安全的单段目录名。
 */
void ConfigurePluginPaths(PluginProcessOptions& options, std::string_view component);

/** @brief 校验独立标量和固定端点；与发布容量的关系由宿主装配时验证。 */
void ValidatePluginProcessOptions(const PluginProcessOptions& options);

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H
