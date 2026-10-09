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

#include "contracts/PluginDescriptor.h"

namespace dcp {
class YamlReader;
}

namespace dcp::plugin {

/** @brief 包路径和身份目录由具体 Main 使用；宿主只接收已确定的进程配置。 */
struct PluginProcessOptions
{
    std::string listenEndpoint;
    std::string advertiseEndpoint;
    std::string platformEndpoint;
    std::string instanceName;
    std::size_t rpcThreads = 4;
    std::size_t allowedThreads = 1;
    std::chrono::milliseconds heartbeatInterval{5000};
    std::chrono::milliseconds registrationRetryBackoff{1000};
    std::chrono::milliseconds registrationTimeout{3000};
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};
    std::size_t maxLiveSessions = 64;
    std::size_t maxRetainedInputBytes = 64 * 1024 * 1024;
    std::size_t maxCallInputBytes = 64 * 1024 * 1024;
    std::size_t maxCallWindow = 4;
    std::filesystem::path temporaryDataDirectory = "data/plugin_data";
    std::size_t maxTemporaryDataBytes = 1024 * 1024 * 1024;
    /// 空列表表示启用完整定义；非空列表须为发布的有效非重复子集。
    std::vector<std::string> enabledOperations;
    /// 具体程序的操作资源合同，可低于完整发布总额；宿主按实例覆盖取更小值并登记实际能力。
    std::vector<PluginOperationCapability> operationCapabilities;
    /// 缺失表示继承发布声明；显式值仅能降低容量，maxQueued=0 表示不排队。
    std::optional<std::size_t> maxRunning;
    std::optional<std::size_t> maxQueued;
    std::optional<std::size_t> maxQueuedBytes;
    std::optional<std::size_t> maxInputBytes;
    std::optional<std::size_t> maxResultBytes;
};

/** @brief 读取实例 YAML 的公共启动配置；数据路径和插件特有参数由具体进程读取。 */
PluginProcessOptions ReadPluginProcessOptions(const YamlReader& reader);

/** @brief 校验独立标量和固定端点；与发布容量的关系由宿主装配时验证。 */
void ValidatePluginProcessOptions(const PluginProcessOptions& options);

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H
