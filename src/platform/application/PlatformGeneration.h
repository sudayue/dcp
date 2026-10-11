#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_GENERATION_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_GENERATION_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "PlatformOptions.h"
#include "contracts/ExecutionContract.h"

namespace brpc {
class Server;
}
namespace dcp {
class ControlRuntime;
class ExecutionRuntime;
class TaskInvocationClient;
namespace data {
class ProducerDataStore;
class DataClient;
class DataProducerRpc;
class DataResolverRpc;
}  // namespace data

/** @brief 一次 Platform 启动的稳定资源所有者，维护跨能力的绑定、启动和真实排空顺序。
 * options 由 PlatformApp 持有至本对象析构。能力对象在构造完整后才发布，准备期间不启动角色服务或监听。
 * Start 异常后仍须调用 Drain；Drain 失败时禁止析构或重启，整代保留供后续重试。
 * 方法由 App 生命周期协议串行调用；准入事实及 Close 的锁外借用由 App 维护。
 */
class PlatformGeneration final
{
public:
    explicit PlatformGeneration(const PlatformOptions& options);
    ~PlatformGeneration();
    PlatformGeneration(const PlatformGeneration&) = delete;
    PlatformGeneration& operator=(const PlatformGeneration&) = delete;
    /** @brief 仅新代调用一次；完成全部绑定后启动角色能力及监听，失败抛异常并由 App 统一回滚。 */
    void Start();
    /** @brief 关闭北向及本机执行准入，保留报告、查询、取消和既有数据借用。 */
    void CloseAdmissions();
    /** @brief 在首次停止期限内等待整代拥有的收尾操作；超期保留线程、监听和借用对象供重试。 */
    bool Drain();
    const std::string& InstanceId() const noexcept;
    std::uint64_t LocalDispatchCount() const;
    bool IsNodeRegistered(const std::string& endpoint) const;
    std::size_t PluginChannelCount() const;
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    TaskInvocationClient& ChildProxy();

private:
    void Prepare();
    void CheckStartStage(PlatformStartStage stage) const;
    bool DrainUntil(std::chrono::steady_clock::time_point deadline);
    enum class DrainState
    {
        kIdle,
        kPending,
        kIncomplete,
        kComplete
    };

    const PlatformOptions& m_options;
    const std::string m_instanceId;
    std::unique_ptr<data::ProducerDataStore> m_dataStore;
    std::shared_ptr<data::DataClient> m_dataClient;
    std::unique_ptr<data::DataProducerRpc> m_dataRpc;
    // combined 的控制能力借用本机执行；成功排空后先析构控制，再析构执行。
    std::unique_ptr<ExecutionRuntime> m_execution;
    std::unique_ptr<ControlRuntime> m_control;
    std::unique_ptr<data::DataResolverRpc> m_dataResolver;
    // Server 借用以上 RPC 适配对象，必须先于它们析构；只在 Start 成功后需要 Stop/Join。
    std::unique_ptr<brpc::Server> m_rpc;
    bool m_rpcStarted = false;
    // 收尾线程必须在其借用的能力及监听析构之前结束；重复停止不刷新首次期限。
    std::mutex m_drainMutex;
    std::condition_variable m_drainCondition;
    std::optional<std::chrono::steady_clock::time_point> m_stopDeadline;
    DrainState m_drainState = DrainState::kIdle;
    std::thread m_drainThread;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_PLATFORM_GENERATION_H
