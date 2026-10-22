#ifndef DCP_PLATFORM_API_HTTP_SERVER_OPTIONS_H
#define DCP_PLATFORM_API_HTTP_SERVER_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

namespace dcp {
namespace memory {
class MemoryBudget;
}
/// 北向 HTTP 请求正文的硬上限；不限制响应正文或内部 RPC 消息，单位字节。
inline constexpr std::size_t kMaxHttpInputBytes = 4 * 1024 * 1024;

/** @brief 独立 brpc HTTP 监听及应用接纳、正文和实际传输尾部的资源策略。
 * brpc 普通服务在请求头阶段进入回调，DCP 渐进接收原始正文，并在完整接收成功后交付业务处理器。
 * 正文预算覆盖接收预留与 DCP 拥有的处理尾部，不包含框架/socket 缓冲，也不构成进程 RSS 硬上限。
 * HTTP 与内部 RPC 共享进程 bthread 调度；接纳上限不表示独占线程或排队容量。
 */
struct HttpServerOptions
{
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
    /// Plugins、Metrics 各入口组的应用接纳上限；同步调用等待期间继续占 Plugins 许可。
    std::size_t maxConcurrency = 32;
    /// 监听地址；默认绑定全部网卡，隔离部署建议 127.0.0.1 配合反向代理/防火墙
    std::string listenAddress = "0.0.0.0";
    /// 单请求正文上限，不得超过 4 MiB；已知长度在头阶段检查，chunked 按累计长度检查。
    std::size_t payloadMaxLength = kMaxHttpInputBytes;
    /// 接收预留与仍持有请求正文的局部逻辑字节预算；结果发送只从统一进程预算取得保护空间。
    std::size_t maxBufferedPayloadSize = 256 * 1024 * 1024;
    /// 从请求头进入 DCP 回调起算的正文接收绝对期限，单位毫秒；持续收到数据不延长期限。
    std::chrono::milliseconds receiveTimeout{60000};
    /// 连接空闲期限，单位毫秒；必须为正整数秒，不保证持续低速上传的总时长。
    std::chrono::milliseconds idleTimeout{5000};
    /// 完整结果读取准备的绝对期限，单位毫秒；读取租约仍由结果 IOBuf 保留到尾部结束。
    std::chrono::milliseconds downloadTimeout{120000};
};

}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_SERVER_OPTIONS_H
