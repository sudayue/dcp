/**
 * @file PluginService.h
 * @brief Worker Plugin 目录与异步计算业务入口
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_SERVICE_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_SERVICE_H

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/types.h>

#include "PluginDirectory.h"
#include "platform/node/PluginPublication.h"

namespace dcp {

using PluginInvocationPort = std::function<void(
    node_execution::PluginTarget, execution_contract::BoundExecution, node_execution::TimePoint,
    execution_contract::ExecutionDone
)>;

/**
 * @brief PluginService 外围回调
 *
 * 实例移除只有**一个**统一出口 `removedCallback`：心跳过期、实例替换、计算失败摘除
 * 与显式移除均经 `HandleRemoval` 触发，携带被移除实例的准确身份。不得再为某一条
 * 移除路径单独增加回调，否则装配层漏接时该路径的资源（如 Channel 缓存）会静默泄漏。
 * `stoppingCallback` 是批量语义（清空全部缓存），不属于逐实例移除事件。
 */
struct PluginServiceOptions
{
    std::chrono::milliseconds expirySweepInterval{1000};
    /// 任一实例被移除时触发（唯一移除出口），参数携带旧实例的 endpoint + instanceId
    std::function<void(const node_execution::PluginRemoved&)> removedCallback;
    std::function<void()> pluginsChangedCallback;
    std::function<void()> stoppingCallback;
};

enum class PluginServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

/** @brief 组合目录与执行端口，并周期清理过期 v3 实例。 */
class PluginService
{
public:
    PluginService(PluginServiceOptions options, PluginDirectory& directory, PluginInvocationPort invoke);
    ~PluginService();

    PluginService(const PluginService&) = delete;
    PluginService& operator=(const PluginService&) = delete;

    bool Start();
    void Stop();
    RegisterResult ReplaceVerified(const node_execution::RegisterPluginCommand& command);
    bool Touch(const node_execution::RuntimeToken& token);
    /** @brief 异步计算并在完成路径收敛失效实例；由 NodeExecutionService 保证排空期间存活 */
    /** @brief 转发已建立业务合同的拥有输入；deadline 为本 Worker 接纳时的本地期限。 */
    void ExecuteAsync(
        node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
        node_execution::TimePoint deadline, execution_contract::ExecutionDone done
    );
    /** @brief 预留首次派发目标；调用者持有预留到回调与发起尾部结束。 */
    std::optional<PluginReservation> ReserveTarget(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes,
        std::string_view expectedInstanceId = {}
    );

    node_execution::PluginProjection CaptureProjection();
    /** @brief 返回完整拥有型实例能力快照，供节点登记会话报告。 */
    std::vector<PluginInstanceAdvertisement> InstanceAdvertisements();
    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
    );
    PluginServiceState GetState() const;
    bool IsCurrent(const node_execution::RuntimeToken& token) const;
    std::size_t PluginCount();

private:
    friend class PluginRegistration;
    RegisterResult CommitVerified(const node_execution::RegisterPluginCommand& command);
    void PublishRegistration(const RegisterResult& result);
    execution_contract::ExecutionDone Completion(
        node_execution::PluginTarget target, execution_contract::ExecutionDone done
    );
    static void* ExpiryRoutine(void* argument);
    void RunExpiryLoop();
    void ExpireHeartbeats();
    void HandleRemoval(const node_execution::PluginRemoved& removed);
    void HandleRemovals(const std::vector<node_execution::PluginRemoved>& removed);
    void NotifyPluginsChanged();

    PluginServiceOptions m_options;
    PluginDirectory& m_directory;
    PluginInvocationPort m_invoke;
    std::atomic<PluginServiceState> m_state{PluginServiceState::kCreated};
    bthread_t m_expiryThread = 0;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_SERVICE_H
