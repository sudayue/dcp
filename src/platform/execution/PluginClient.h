/**
 * @file PluginClient.h
 * @brief 节点对插件 v9 实例的只读探测客户端
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_CLIENT_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_CLIENT_H

#include <chrono>
#include <string>

#include "PluginTypes.h"

namespace dcp {

/** @brief 校验探针期限为正 int 毫秒值；无效时抛出 std::invalid_argument。 */
void ValidatePluginProbeTimeout(std::chrono::milliseconds probeTimeout);

/** @brief 对固定插件端点发起一次只读 Probe；查询不创建执行通道或重放计算。 */
class PluginClient
{
public:
    explicit PluginClient(std::chrono::milliseconds probeTimeout = std::chrono::milliseconds(3000));
    ~PluginClient();

    PluginClient(const PluginClient&) = delete;
    PluginClient& operator=(const PluginClient&) = delete;

    /** @brief 通过 v9 探测并校验完整描述、实际实例与运维名称。 */
    PluginProbeResult Probe(const std::string& endpoint);

private:
    const std::chrono::milliseconds m_probeTimeout;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_CLIENT_H
