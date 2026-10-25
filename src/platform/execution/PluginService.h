/**
 * @file PluginService.h
 * @brief Worker Plugin 目录与实例寿命业务入口
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_SERVICE_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_SERVICE_H

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/types.h>

#include "PluginDirectory.h"
#include "contracts/PluginRegistration.h"

namespace dcp {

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
    /// 任一实例被移除时触发（唯一移除出口），参数携带旧实例的 endpoint + instanceId + sessionId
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

/** @brief 管理插件登记与目录通知，并周期清理过期实例。
 * 整代所有者串行调用 Start/Stop，不能并发操作生命周期；目录业务入口由自身同步边界保护。
 */
class PluginService
{
public:
    PluginService(PluginServiceOptions options, PluginDirectory& directory);
    ~PluginService();

    PluginService(const PluginService&) = delete;
    PluginService& operator=(const PluginService&) = delete;

    /** @brief Created 启动清扫线程，Running 时幂等成功；线程创建失败恢复 Created，可重试。
     * Stopping/Stopped 不可重启；成功仅表示目录后台服务可用，不代表节点登记或任务执行就绪。
     */
    bool Start();
    /** @brief 等待清扫线程退出，撤销可见实例并交付移除通知；不证明执行任务已排空。
     * 所有者须先排空任务及目录借用；不能从本服务通知或清扫回调中等待 Stop。
     */
    void Stop();
    node_execution::BeginRegistrationResult BeginRegistration(node_execution::PluginRegistrationAttempt attempt);
    RegisterResult RegisterPlugin(std::string_view sessionId, PluginInstanceAdvertisement command);
    /** @brief 取消待提交握手或撤销准确活动会话；未知/已撤销票据不改变目录。 */
    bool CloseRegistration(const node_execution::PluginRegistrationToken& token);
    bool Touch(const node_execution::PluginRegistrationToken& token);
    /** @brief 预留首次派发目标；调用者持有预留到回调与发起尾部结束。 */
    std::optional<PluginReservation> ReserveTarget(
        const PluginSelection& selection, std::size_t inputSize, std::string_view expectedInstanceId = {}
    );

    node_execution::PluginProjection CaptureProjection();
    /** @brief 返回完整拥有型实例能力快照，供节点登记会话报告。 */
    std::shared_ptr<const std::vector<PluginInstanceAdvertisement>> InstanceAdvertisements();
    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::PluginRegistrationToken& expected, node_execution::PluginRemovalReason reason
    );
    PluginServiceState GetState() const;
    bool IsCurrent(const node_execution::RuntimeToken& token) const;
    std::size_t PluginCount();

private:
    void PublishRegistration(const RegisterResult& result);
    static void* ExpiryRoutine(void* argument);
    void RunExpiryLoop();
    void ExpireHeartbeats();
    void HandleRemoval(const node_execution::PluginRemoved& removed);
    void HandleRemovals(const std::vector<node_execution::PluginRemoved>& removed);
    void NotifyPluginsChanged();

    PluginServiceOptions m_options;
    PluginDirectory& m_directory;
    std::atomic<PluginServiceState> m_state{PluginServiceState::kCreated};
    bthread_t m_expiryThread = 0;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_SERVICE_H
