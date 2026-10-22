#ifndef DCP_PLATFORM_NODE_NODE_REPORT_LIMITS_H
#define DCP_PLATFORM_NODE_NODE_REPORT_LIMITS_H

#include <chrono>
#include <cstddef>
#include <limits>

#include "NodeTypes.h"
#include "contracts/PluginMemory.h"

namespace dcp {
/// 单节点一次完整报告的插件实例上限；分块接收与本地目录接纳共用。
inline constexpr std::size_t kMaxReportedPluginInstances = 4096;
/// 单个上报 RPC 的编码正文上限，给 4 MiB 框架消息及协议元数据保留余量。
inline constexpr std::size_t kNodeReportChunkBytes = 1024 * 1024;
/// 与控制侧同时传输数一致；接收及提交共用名额，每个节点端点最多一份报告。
inline constexpr std::size_t kMaxPendingNodeReports = 4;
/// 保留旧框架可承载的单份报告容量；累计编码字节预算不等于进程 RSS 上限。
inline constexpr std::size_t kMaxPendingNodeReportBytes = 512U * 1024 * 1024;
/// 未完成报告的首次接收绝对期限，与默认节点租约一致，不随新块延长。
inline constexpr auto kNodeReportReceiveTimeout = std::chrono::seconds(15);

/** @brief 报告动态正文的保守驻留字节；包含容器容量、字符串容量和槽位/路由索引包络。 */
inline std::size_t NodeReportMemoryBytes(const NodePluginReport& report)
{
    std::size_t bytes = sizeof(NodePluginReport);
    const auto add = [&bytes](std::size_t count) {
        bytes = count > std::numeric_limits<std::size_t>::max() - bytes ? std::numeric_limits<std::size_t>::max()
                                                                        : bytes + count;
    };
    add(report.session.endpoint.capacity() + report.session.instanceId.capacity());
    add(report.instances.capacity() * sizeof(PluginInstanceAdvertisement));
    for (const auto& instance : report.instances) {
        add(PluginInstanceMemoryBytes(instance));
        // 每实例的共享槽及多个路由/版本键只含有界身份字段，留足节点及字符串分配包络。
        add(1024);
    }
    return bytes;
}
}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_REPORT_LIMITS_H
