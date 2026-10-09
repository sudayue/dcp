/**
 * @file PluginService.cpp
 * @brief Worker Plugin 目录与异步计算业务入口实现
 */

#include "PluginService.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <bthread/bthread.h>

#include "infra/log/Log.h"

namespace dcp {
bool PluginService::IsCurrent(const node_execution::RuntimeToken& token) const
{
    return m_directory.Contains(token);
}
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

template <typename TCallback, typename... TArgs>
void InvokeNoThrow(const char* name, TCallback&& callback, TArgs&&... args)
{
    try {
        if constexpr (std::is_constructible_v<bool, std::decay_t<TCallback>>) {
            if (!static_cast<bool>(callback)) {
                return;
            }
        }
        std::forward<TCallback>(callback)(std::forward<TArgs>(args)...);
    } catch (const std::exception& error) {
        ERRLOG("回调 [%s] 抛出异常: %s", name, error.what());
    } catch (...) {
        ERRLOG("回调 [%s] 抛出未知异常", name);
    }
}

}  // namespace

PluginService::PluginService(PluginServiceOptions options, PluginDirectory& directory, PluginInvocationPort invoke)
    : m_options(std::move(options))
    , m_directory(directory)
    , m_invoke(std::move(invoke))
{
}

PluginService::~PluginService()
{
    Stop();
}

bool PluginService::Start()
{
    PluginServiceState expected = PluginServiceState::kCreated;
    if (!m_state.compare_exchange_strong(expected, PluginServiceState::kRunning)) {
        return m_state.load() == PluginServiceState::kRunning;
    }
    if (bthread_start_background(&m_expiryThread, nullptr, ExpiryRoutine, this) != 0) {
        m_state.store(PluginServiceState::kCreated);
        return false;
    }
    return true;
}

void PluginService::Stop()
{
    PluginServiceState expected = PluginServiceState::kRunning;
    if (!m_state.compare_exchange_strong(expected, PluginServiceState::kStopping)) {
        return;
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_waitCondition.notify_all();
    }
    if (m_expiryThread != 0) {
        bthread_join(m_expiryThread, nullptr);
        m_expiryThread = 0;
    }
    const auto removed = m_directory.Clear(node_execution::PluginRemovalReason::kWorkerStopping);
    InvokeNoThrow("PluginService.Stopping", m_options.stoppingCallback);
    HandleRemovals(removed);
    m_state.store(PluginServiceState::kStopped);
}

RegisterResult PluginService::ReplaceVerified(const node_execution::RegisterPluginCommand& command)
{
    auto result = CommitVerified(command);
    PublishRegistration(result);
    return result;
}

RegisterResult PluginService::CommitVerified(const node_execution::RegisterPluginCommand& command)
{
    return m_directory.ReplaceVerified(command);
}

void PluginService::PublishRegistration(const RegisterResult& result)
{
    if (result.replaced.has_value()) {
        HandleRemoval(*result.replaced);
    }
    if (result.IsChanged()) {
        NotifyPluginsChanged();
    }
}

bool PluginService::Touch(const node_execution::RuntimeToken& token)
{
    return m_directory.Touch(token);
}

execution_contract::ExecutionDone PluginService::Completion(
    node_execution::PluginTarget target, execution_contract::ExecutionDone done
)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    struct CompletionState
    {
        bthread::Mutex mutex;
        execution_contract::ExecutionDone done;
    };
    auto state = std::make_shared<CompletionState>();
    state->done = std::move(done);
    return [this, target = std::move(target), state](ExecutionOutcome result) mutable {
        execution_contract::ExecutionDone completion;
        {
            std::lock_guard<bthread::Mutex> lock(state->mutex);
            completion = std::move(state->done);
        }
        if (!completion) {
            return;
        }
        try {
            if (result.Code() == ExecutionCode::kTransportFailure ||
                result.Code() == ExecutionCode::kInstanceMismatch) {
                const auto reason = result.Code() == ExecutionCode::kInstanceMismatch
                                        ? node_execution::PluginRemovalReason::kCalculateInstanceMismatch
                                        : node_execution::PluginRemovalReason::kCalculateTransportFailed;
                const auto removed = m_directory.Remove({target.rpcEndpoint, target.instanceId}, reason);
                if (removed) {
                    HandleRemoval(*removed);
                    NotifyPluginsChanged();
                }
                const bool notStarted = result.WasNotStarted();
                result = ExecutionOutcome::Failed(
                    ExecutionCode::kUnavailable, result.Message(), result.Diagnostics(), result.ExternalCode(),
                    result.ExecutionMayContinue()
                );
                if (notStarted) {
                    result.ConfirmNotStarted();
                }
            } else if (result.Code() == ExecutionCode::kTimeout) {
                WARNLOG(
                    "插件调用超时：endpoint=%s instance_id=%s", target.rpcEndpoint.c_str(), target.instanceId.c_str()
                );
            }
        } catch (const std::exception& error) {
            result = ExecutionOutcome::Failed(
                ExecutionCode::kInternal, "处理插件结果异常：" + std::string(error.what()), {}, std::nullopt,
                result.ExecutionMayContinue()
            );
        }
        InvokeNoThrow("PluginService 完成", completion, std::move(result));
    };
}

void PluginService::ExecuteAsync(
    node_execution::PluginTarget target, execution_contract::ExecutionInvocation invocation,
    node_execution::TimePoint deadline, execution_contract::ExecutionDone done
)
{
    auto complete = Completion(target, std::move(done));
    if (!m_invoke || GetState() == PluginServiceState::kStopping || GetState() == PluginServiceState::kStopped) {
        complete(ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "插件执行入口尚未就绪或正在停止"));
        return;
    }
    try {
        m_invoke(std::move(target), std::move(invocation), deadline, complete);
    } catch (const std::exception& error) {
        complete(ExecutionOutcome::Failed(
            ExecutionCode::kInternal, "调用插件异常：" + std::string(error.what()), {}, std::nullopt, true
        ));
    } catch (...) {
        complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "调用插件发生未知异常", {}, std::nullopt, true));
    }
}

std::optional<PluginReservation> PluginService::ReserveTarget(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes,
    std::string_view expectedInstanceId
)
{
    return m_directory.Reserve(selection, inputBytes, maxResultBytes, expectedInstanceId);
}
node_execution::PluginProjection PluginService::CaptureProjection()
{
    return m_directory.Capture();
}

std::optional<node_execution::PluginRemoved> PluginService::Remove(
    const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
)
{
    const auto removed = m_directory.Remove(expected, reason);
    if (removed.has_value()) {
        // 显式移除与心跳过期/实例替换走**同一**出口，避免装配层漏接某条路径
        // 而使该路径的 Channel 缓存静默泄漏
        HandleRemoval(*removed);
        NotifyPluginsChanged();
    }
    return removed;
}

PluginServiceState PluginService::GetState() const
{
    return m_state.load();
}

std::size_t PluginService::PluginCount()
{
    return m_directory.Count();
}

std::vector<PluginInstanceAdvertisement> PluginService::InstanceAdvertisements()
{
    std::vector<PluginInstanceAdvertisement> result;
    for (auto& instance : CaptureProjection().plugins) {
        result.push_back(
            {instance.instanceId, instance.rpcEndpoint, instance.instanceName,
             MakePluginAdvertisement(std::move(instance.descriptor), instance.policy)}
        );
    }
    return result;
}

void* PluginService::ExpiryRoutine(void* argument)
{
    static_cast<PluginService*>(argument)->RunExpiryLoop();
    return nullptr;
}

void PluginService::RunExpiryLoop()
{
    // 过期收敛的唯一入口：公共 API（ReplaceVerified/ReserveTarget/Touch 等）不做前置扫描，
    // 死实例最迟一个清扫周期内被移除并触发 removedCallback；期间各查询按心跳截止时间过滤
    const auto interval = std::max(std::chrono::milliseconds(1), m_options.expirySweepInterval);
    while (m_state.load() == PluginServiceState::kRunning) {
        std::unique_lock<bthread::Mutex> lock(m_waitMutex);
        m_waitCondition.wait_for(lock, interval.count() * 1000);
        lock.unlock();
        if (m_state.load() == PluginServiceState::kRunning) {
            ExpireHeartbeats();
        }
    }
}

void PluginService::ExpireHeartbeats()
{
    HandleRemovals(m_directory.Expire());
}

void PluginService::HandleRemoval(const node_execution::PluginRemoved& removed)
{
    InvokeNoThrow("PluginService.Removed", m_options.removedCallback, removed);
}

void PluginService::HandleRemovals(const std::vector<node_execution::PluginRemoved>& removed)
{
    if (removed.empty()) {
        return;
    }
    for (const auto& instance : removed) {
        HandleRemoval(instance);
    }
    NotifyPluginsChanged();
}

void PluginService::NotifyPluginsChanged()
{
    InvokeNoThrow("PluginService.PluginsChanged", m_options.pluginsChangedCallback);
}

}  // namespace dcp
