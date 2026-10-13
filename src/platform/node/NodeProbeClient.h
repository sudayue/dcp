/**
 * @file NodeProbeClient.h
 * @brief 控制反向探测节点 v10 执行服务客户端
 */

#ifndef DCP_PLATFORM_NODE_NODE_PROBE_CLIENT_H
#define DCP_PLATFORM_NODE_NODE_PROBE_CLIENT_H

#include <cstdint>
#include <string>

#include "NodeTypes.h"

namespace dcp {

/** @brief Worker Probe 客户端超时配置 */
struct NodeProbeClientOptions
{
    /// 建立连接及探测请求的最长等待，单位毫秒。
    int connectTimeout = 1000;
    int timeout = 1000;
};

/** @brief 对固定节点 endpoint 发起一次无自动重试的 v10 Probe。 */
class NodeProbeClient final
{
public:
    explicit NodeProbeClient(NodeProbeClientOptions options = {});

    /** @brief 探测 endpoint 当前实际 Worker instance 与 capacity */
    /** @brief 校验 v10 版本、实际 UUID 与容量；每次探测禁用自动重试。 */
    NodeProbeResult Probe(const std::string& endpoint) const;

private:
    NodeProbeClientOptions m_options;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_PROBE_CLIENT_H
