/** @brief 准确scope的短时状态与取消RPC；不发起或重放业务。 */
#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_CONTROL_CLIENT_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_CONTROL_CLIENT_H

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "contracts/ExecutionContract.h"

namespace dcp {
enum class ExecutionControlDestination
{
    kPlugin,
    kNode,
};

/** @brief 同步短RPC在锁外使用；调用对象寿命覆盖返回，未知状态不会转换为退出。 */
class ExecutionControlClient final
{
public:
    ExecutionControlClient(std::string endpoint, ExecutionControlDestination destination, int timeout = 200);
    ~ExecutionControlClient();
    std::optional<execution_contract::ExecutionState> Query(
        const std::string& taskId, const std::string& expectedInstanceId
    ) const;
    bool Cancel(
        const std::string& taskId, execution_contract::ExecutionCode reason, const std::string& expectedInstanceId
    ) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

/** @brief 当前实例的控制通道所有者；淘汰不影响仍在途调用的共享通道。
 * current 只读取当前实例事实，缓存锁内调用，不得重入本对象；RPC 始终在缓存锁外发起。
 */
class ExecutionControlChannels final
{
public:
    explicit ExecutionControlChannels(ExecutionControlDestination destination);
    ~ExecutionControlChannels() = default;
    ExecutionControlChannels(const ExecutionControlChannels&) = delete;
    ExecutionControlChannels& operator=(const ExecutionControlChannels&) = delete;
    ExecutionControlChannels(ExecutionControlChannels&&) = delete;
    ExecutionControlChannels& operator=(ExecutionControlChannels&&) = delete;

    std::shared_ptr<ExecutionControlClient> Acquire(
        const std::string& endpoint, const std::string& instanceId, const std::function<bool()>& current
    );
    void Retire(const std::string& endpoint, const std::string& instanceId);
    std::size_t ChannelCount() const;

private:
    const ExecutionControlDestination m_destination;
    mutable std::mutex m_mutex;
    std::map<std::pair<std::string, std::string>, std::shared_ptr<ExecutionControlClient>> m_clients;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_EXECUTION_EXECUTION_CONTROL_CLIENT_H
