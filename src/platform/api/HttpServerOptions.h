#ifndef DCP_PLATFORM_API_HTTP_SERVER_OPTIONS_H
#define DCP_PLATFORM_API_HTTP_SERVER_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <string>

namespace dcp {
/**
 * @brief 北向 HTTP 监听与资源上限配置
 *
 * 两项上限共同约束停机排空时延：cpp-httplib 的 `ThreadPool::shutdown()` 只置停止标志，
 * 工作线程仍会先排空已排队任务再退出，且未提供丢弃已排队任务的接口。因此 `Join()`
 * 的最坏时延只能由队列上限前置收敛：
 *
 *     Join() 最坏时延 ≈ maxQueuedRequests / workerThreads × 单请求最坏时延
 *
 * 请求读写受连接超时限制；下载分段读取，但持续低速传输可能延长排空时间。
 */
struct HttpServerOptions
{
    /// 请求处理线程池大小，必须大于 0；元数据处理与下载共享这一有限线程池。
    int workerThreads = 32;
    /// 监听地址；默认绑定全部网卡，隔离部署建议 127.0.0.1 配合反向代理/防火墙
    std::string listenAddress = "0.0.0.0";
    /// 待处理请求上限；必须大于 0（cpp-httplib 中 0 表示不限制，会使 Join 排空无界）
    std::size_t maxQueuedRequests = 256;
    /// 单请求体字节上限；必须大于 0（cpp-httplib 默认 100 MiB，不是本项目的内存预算）
    std::size_t payloadMaxLength = 16 * 1024 * 1024;
    /// 监听线程就绪握手期限；失败后同步撤销绑定。
    std::chrono::milliseconds listenReadyTimeout{5000};
    /// 所有正在读取/适配的请求体共用的字节预算。
    std::size_t maxBufferedPayloadBytes = 64 * 1024 * 1024;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_SERVER_OPTIONS_H
