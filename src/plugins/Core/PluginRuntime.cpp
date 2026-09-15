/**
 * @file PluginRuntime.cpp
 * @brief Plugin 进程同步计算运行时实现
 */

#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"

namespace dcp::plugin {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

struct PluginRuntime::Impl : std::enable_shared_from_this<Impl>
{
    Impl(std::unique_ptr<PluginExecutor> runtimeExecutor, PluginRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor)), options(std::move(runtimeOptions))
    {
        options.maxRunning = std::max<std::size_t>(1, options.maxRunning);
        if (options.shutdownTimeout.count() <= 0 || !options.shutdown) {
            throw std::invalid_argument("Runtime 停止期限必须为正且需要停止通知对象");
        }
    }

    ExecutionOutcome Execute(std::string_view data)
    {
        // 零成本边界检查先行：超限载荷不付出完整 JSON 解析开销
        if (data.empty() || data.size() > options.maxPayloadBytes) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "输入必须是大小受限的 JSON object");
        }
        const nlohmann::json payload = nlohmann::json::parse(data, nullptr, false);
        if (payload.is_discarded() || !payload.is_object()) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "输入必须是大小受限的 JSON object");
        }

        struct AsyncExecutionState
        {
            ExecutionOutcome result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行尚未完成");
            bool done = false;
        };
        const auto outcome = std::make_shared<AsyncExecutionState>();
        const std::string payloadCopy(data);
        {
            std::unique_lock<std::mutex> lock(mutex);
            if (state != PluginRuntimeState::kRunning ||
                (activeCount >= options.maxRunning && waitingCount >= options.maxQueued)) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 不可用或执行队列已满");
            }
            ++waitingCount;
            condition.wait(
                lock, [this] { return state != PluginRuntimeState::kRunning || activeCount < options.maxRunning; });
            --waitingCount;
            condition.notify_all();
            if (state != PluginRuntimeState::kRunning) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 已故障或正在停止");
            }
            ++activeCount;
        }

        try {
            // 算法结束才归还实际槽位；线程持有执行器及其动态库，RPC 返回不释放这些资源。
            std::thread worker([self = shared_from_this(), payloadCopy, outcome] {
                {
                    std::lock_guard<std::mutex> lock(self->mutex);
                    if (self->state != PluginRuntimeState::kRunning) {
                        outcome->result =
                            ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行启动前 Runtime 已停止接纳");
                        outcome->done = true;
                        --self->activeCount;
                        self->condition.notify_all();
                        return;
                    }
                }
                ExecutionOutcome result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行尚未完成");
                try {
                    result = self->MapResult(self->executor->Execute(payloadCopy));
                } catch (const std::exception& error) {
                    result = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed,
                                                      "执行器异常: " + std::string(error.what()));
                } catch (...) {
                    result = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行器发生未知异常");
                }
                {
                    std::lock_guard<std::mutex> lock(self->mutex);
                    outcome->result = std::move(result);
                    outcome->done = true;
                    --self->activeCount;
                }
                self->condition.notify_all();
            });
            worker.detach();
        } catch (const std::exception& error) {
            std::lock_guard<std::mutex> lock(mutex);
            --activeCount;
            condition.notify_all();
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法启动执行线程: " + std::string(error.what()));
        }

        std::unique_lock<std::mutex> lock(mutex);
        const auto finished = [this, &outcome] { return outcome->done || state != PluginRuntimeState::kRunning; };
        if (options.executionTimeout.count() <= 0) {
            condition.wait(lock, finished);
        } else if (!condition.wait_for(lock, options.executionTimeout, finished)) {
            state = PluginRuntimeState::kFaulted;
            options.shutdown->Request(options.shutdownTimeout, true);
            condition.notify_all();
            return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态");
        }
        if (!outcome->done) {
            return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 已故障或正在停止");
        }
        return std::move(outcome->result);
    }

    ExecutionOutcome MapResult(PluginExecuteResult result) const
    {
        if (!result.success) {
            return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed,
                                            result.errorMessage.empty() ? "执行失败" : result.errorMessage);
        }
        const nlohmann::json output = nlohmann::json::parse(result.resultJson, nullptr, false);
        if (result.resultJson.size() > options.maxResultBytes || output.is_discarded() || !output.is_object()) {
            return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果必须是大小受限的 JSON object");
        }
        return ExecutionOutcome::Succeeded(std::move(result.resultJson), "ok");
    }

    void RequestStop()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == PluginRuntimeState::kStopped) {
            return;
        }
        options.shutdown->Request(options.shutdownTimeout);
        state = PluginRuntimeState::kStopping;
        condition.notify_all();
    }

    bool WaitStopped()
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (!condition.wait_until(lock, options.shutdown->Deadline(),
                                  [this] { return waitingCount == 0 && activeCount == 0; })) {
            return false;
        }
        state = PluginRuntimeState::kStopped;
        return true;
    }

    std::unique_ptr<PluginExecutor> executor;
    PluginRuntimeOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::size_t activeCount = 0;
    std::size_t waitingCount = 0;
    PluginRuntimeState state = PluginRuntimeState::kRunning;
};

PluginRuntime::PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(options)))
{
}

PluginRuntime::~PluginRuntime()
{
    Stop();
}

ExecutionOutcome PluginRuntime::Calculate(std::string_view data)
{
    const auto impl = m_impl;
    return impl->Execute(data);
}

const PluginIdentity& PluginRuntime::Identity() const noexcept
{
    return m_impl->executor->Identity();
}

void PluginRuntime::Stop()
{
    RequestStop();
    WaitStopped();
}

void PluginRuntime::RequestStop()
{
    m_impl->RequestStop();
}

bool PluginRuntime::WaitStopped()
{
    return m_impl->WaitStopped();
}

PluginRuntimeState PluginRuntime::State() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->state;
}

const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_impl->options.instanceId;
}

}  // namespace dcp::plugin
