#ifndef DCP_PLATFORM_NODE_NODE_REPORT_LIMITS_H
#define DCP_PLATFORM_NODE_NODE_REPORT_LIMITS_H

#include <chrono>
#include <cstddef>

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
}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_REPORT_LIMITS_H
