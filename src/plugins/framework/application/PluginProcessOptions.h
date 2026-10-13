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

#include "contracts/PluginContract.h"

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
    std::size_t maxRetainedInputSize = 64 * 1024 * 1024;  ///< 所有根/子调用仍持有的输入总容量，单位字节。
    std::size_t maxCallInputSize = 64 * 1024 * 1024;  ///< 单次集合输入容量上限，单位字节。
    std::size_t maxCallWindow = 4;
    std::filesystem::path payloadDirectory = "data/plugin_payload";
    std::size_t maxPayloadCacheSize = 1024 * 1024 * 1024;  ///< 本地正文文件缓存容量上限，单位字节。
    /// 空列表表示启用完整定义；非空列表须为发布的有效非重复子集。
    std::vector<std::string> enabledOperations;
    /// 具体程序的操作资源合同，可低于完整发布总额；宿主按实例覆盖取更小值并登记实际能力。
    std::vector<PluginOperationCapability> operationCapabilities;
    /// 缺失表示继承发布声明；显式值仅能降低容量，maxQueued=0 表示不排队。
    std::optional<std::size_t> maxRunning;
    std::optional<std::size_t> maxQueued;
    std::optional<std::size_t> maxQueuedSize;  ///< 排队正文总容量上限，单位字节；与排队项数分开。
    std::optional<std::size_t> maxInputSize;   ///< 单次输入容量上限，单位字节。
    std::optional<std::size_t> maxResultSize;  ///< 单次结果容量上限，单位字节。
};

/** @brief 读取实例 YAML 的公共启动配置；容量单位为字节，时长单位为毫秒。
 * @throws std::invalid_argument 出现已移除的公共配置键或值违反公共启动合同。
 * @note 数据路径和插件特有参数由具体进程读取，不能用旧公共键静默保留默认值。
 */
PluginProcessOptions ReadPluginProcessOptions(const YamlReader& reader);

/** @brief 校验独立标量和固定端点；与发布容量的关系由宿主装配时验证。 */
void ValidatePluginProcessOptions(const PluginProcessOptions& options);

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PROCESS_OPTIONS_H
