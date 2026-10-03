#ifndef DCP_ACOUSTIC_CLIENT_OPTIONS_H
#define DCP_ACOUSTIC_CLIENT_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

namespace dcp::acoustic {
/** @brief 对象构造仅复制配置；配置错误由 Calculate 返回。
 * @note 首期使用 HTTP 和数值 IP 地址或 localhost，端口必须显式给出。
 * 无精确版本时只接受一个兼容的在线发布；多个发布返回歧义错误，不自动选最新。
 * 总期限包含回调时间；本地同步文件 I/O 和用户回调无法强制中断。
 */
struct ClientOptions
{
    std::string endpoint;
    std::string pluginId = "dcp.acoustic_tl";
    std::optional<std::string> version;
    std::optional<std::string> packageDigest;
    std::chrono::milliseconds timeout{120000};
    std::chrono::milliseconds requestTimeout{5000};
    std::chrono::milliseconds pollInterval{20};
    std::size_t maxInFlight = 4;
    std::size_t maxInputBytes = 16 * 1024 * 1024;
    std::size_t maxBufferedInputBytes = 64 * 1024 * 1024;
    /** @brief 全部角色结果及一次顺序下载解码的预留预算，不是进程 RSS 硬上限。 */
    std::size_t maxResultBytes = 256 * 1024 * 1024;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_CLIENT_OPTIONS_H
