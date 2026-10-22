/** @brief 节点控制端通信配置；会话身份、容量和心跳由 NodeSession 持有。 */
#ifndef DCP_PLATFORM_NODE_NODE_CONTROL_CLIENT_OPTIONS_H
#define DCP_PLATFORM_NODE_NODE_CONTROL_CLIENT_OPTIONS_H
#include <memory>
#include <string>

namespace dcp {
namespace memory {
class MemoryBudget;
}
struct NodeControlClientOptions
{
    std::string controlEndpoint;
    /// 控制 RPC 与连接等待期限，单位毫秒。
    int rpcTimeout = 3000;
    int connectTimeout = 1000;
    std::shared_ptr<memory::MemoryBudget> memoryBudget{};
};

/** @brief 校验通信期限；无效时抛出 std::invalid_argument，不建立通道。 */
void ValidateNodeControlClientOptions(const NodeControlClientOptions& options);
}  // namespace dcp
#endif
