/** @file PluginRuntime.cpp
 * @brief Plugin 有界排队、算法执行与完成通知
 */
#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "Json/JsonObjectText.h"
#include "Log/Log.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;
using Clock = std::chrono::steady_clock;

/** @brief 隔离完成函数异常；完成权已转移，异常不能触发第二次交付 */
void Deliver(ExecutionDone done, ExecutionOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (const std::exception& error) {
        ERRLOG("Runtime 完成通知异常：%s", error.what());
    } catch (...) {
        ERRLOG("Runtime 完成通知发生未知异常");
    }
}

ExecutionOutcome MapResult(PluginExecuteResult result, const PluginExecutionLimits& limits)
{
    if (!result.success) {
        const std::string message = result.errorMessage.empty() ? "执行失败" : result.errorMessage;
        if (!result.resultJson.empty() && result.resultJson.size() <= limits.maxResultBytes &&
            common::IsJsonObjectText(result.resultJson)) {
            return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, message, std::move(result.resultJson));
        }
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, message);
    }
    if (result.resultJson.size() > limits.maxResultBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果超过大小限制");
    }
    return ExecutionOutcome::Succeeded(std::move(result.resultJson), "ok");
}
}  // namespace

struct PluginRuntime::Impl : std::enable_shared_from_this<Impl>
{
    struct Run
    {
        std::string payload;
        ExecutionDone done;
        Clock::time_point deadline;
    };

    Impl(std::unique_ptr<PluginExecutor> runtimeExecutor, PluginRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor)), options(std::move(runtimeOptions))
    {
        if (!executor || options.maxRunning == 0) {
            throw std::invalid_argument("Runtime 需要执行器且 maxRunning 必须大于 0");
        }
        if (options.shutdownTimeout.count() <= 0 || !options.shutdown) {
            throw std::invalid_argument("Runtime 停止期限必须为正且需要停止通知对象");
        }
    }

    void StartMonitor()
    {
        if (options.executionTimeout.count() > 0) {
            monitor = std::thread([self = shared_from_this()] { self->Monitor(); });
        }
    }

    void CalculateAsync(std::string payload, ExecutionDone done)
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        std::shared_ptr<Run> run;
        try {
            if (payload.empty() || payload.size() > options.maxPayloadBytes || !common::IsJsonObjectText(payload)) {
                Deliver(std::move(done),
                        ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "输入必须是大小受限的 JSON object"));
                return;
            }
            run = std::make_shared<Run>();
            run->payload = std::move(payload);
            run->done = std::move(done);
            bool launch = false;
            bool accepted = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state == PluginRuntimeState::kRunning) {
                    if (running.size() < options.maxRunning) {
                        running.push_back(run);
                        SetDeadline(*run);
                        launch = true;
                        accepted = true;
                    } else if (pending.size() < options.maxQueued) {
                        pending.push_back(run);
                        accepted = true;
                    }
                }
                condition.notify_all();
            }
            if (launch) {
                Launch(std::move(run));
            } else if (!accepted) {
                Deliver(std::move(run->done),
                        ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 不可用或执行队列已满"));
            }
        } catch (const std::exception& error) {
            auto completion = run ? std::move(run->done) : std::move(done);
            if (completion) {
                Deliver(std::move(completion), ExecutionOutcome::Failed(ExecutionCode::kInternal,
                                                                        "无法接纳计算：" + std::string(error.what())));
            }
        }
    }

    /** @brief 锁内登记执行起点，排队时间不计入执行期限 */
    void SetDeadline(Run& run) const
    {
        run.deadline =
            options.executionTimeout.count() > 0 ? Clock::now() + options.executionTimeout : Clock::time_point::max();
    }

    void Launch(std::shared_ptr<Run> run)
    {
        while (run) {
            try {
                std::thread worker([self = shared_from_this(), run]() mutable {
                    // 一个实际执行线程连续消费释放槽位后取得的下一项，不为排队请求创建等待线程。
                    while (run) {
                        auto result =
                            ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行启动前 Runtime 已停止接纳");
                        bool execute = false;
                        {
                            std::lock_guard<std::mutex> lock(self->mutex);
                            execute = self->state == PluginRuntimeState::kRunning;
                        }
                        if (execute) {
                            try {
                                result = MapResult(self->executor->Execute(run->payload), self->options);
                            } catch (const std::exception& error) {
                                result = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed,
                                                                  "执行器异常: " + std::string(error.what()));
                            } catch (...) {
                                result =
                                    ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行器发生未知异常");
                            }
                        }
                        run = self->Finish(run, std::move(result));
                    }
                });
                worker.detach();
                return;
            } catch (const std::exception& error) {
                run = Finish(run, ExecutionOutcome::Failed(ExecutionCode::kInternal,
                                                           "无法启动执行线程: " + std::string(error.what())));
            }
        }
    }

    /** @brief 回调和捕获对象清理后归还真实槽位，再无分配地转移下一项 */
    std::shared_ptr<Run> Finish(const std::shared_ptr<Run>& run, ExecutionOutcome result)
    {
        ExecutionDone completion;
        {
            std::lock_guard<std::mutex> lock(mutex);
            completion = std::move(run->done);
        }
        if (completion) {
            Deliver(std::move(completion), std::move(result));
        }
        std::lock_guard<std::mutex> lock(mutex);
        running.remove(run);
        std::shared_ptr<Run> next;
        if (state == PluginRuntimeState::kRunning && !pending.empty()) {
            next = pending.front();
            running.splice(running.end(), pending, pending.begin());
            SetDeadline(*next);
        }
        condition.notify_all();
        return next;
    }

    /** @brief 取走尚未交付的结果权；真实算法仍保留在 running 中 */
    void FailOutstanding()
    {
        while (true) {
            ExecutionDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!pending.empty()) {
                    completion = std::move(pending.front()->done);
                    pending.pop_front();
                } else {
                    const auto waiting =
                        std::find_if(running.begin(), running.end(), [](const auto& run) { return bool(run->done); });
                    if (waiting == running.end()) {
                        return;
                    }
                    completion = std::move((*waiting)->done);
                }
            }
            Deliver(std::move(completion),
                    ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 已故障或正在停止"));
        }
    }

    void Monitor()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (state == PluginRuntimeState::kRunning) {
            auto deadline = Clock::time_point::max();
            std::shared_ptr<Run> earliest;
            for (const auto& run : running) {
                if (run->done && run->deadline < deadline) {
                    earliest = run;
                    deadline = run->deadline;
                }
            }
            if (!earliest) {
                condition.wait(lock);
            } else if (Clock::now() < deadline) {
                condition.wait_until(lock, deadline);
            } else {
                state = PluginRuntimeState::kFaulted;
                auto completion = std::move(earliest->done);
                lock.unlock();
                options.shutdown->Request(options.shutdownTimeout, true);
                Deliver(std::move(completion),
                        ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态"));
                FailOutstanding();
                return;
            }
        }
    }

    void RequestStop()
    {
        // 与 WaitStopped 共用停止串行化锁，排队回调移出容器后仍属于停止责任。
        std::lock_guard<std::mutex> stopLock(stopMutex);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == PluginRuntimeState::kStopped) {
                return;
            }
            state = PluginRuntimeState::kStopping;
            options.shutdown->Request(options.shutdownTimeout);
            condition.notify_all();
        }
        FailOutstanding();
    }

    bool WaitStopped()
    {
        std::lock_guard<std::mutex> stopLock(stopMutex);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == PluginRuntimeState::kRunning) {
                return false;
            }
        }
        if (monitor.joinable()) {
            monitor.join();
        }
        std::unique_lock<std::mutex> lock(mutex);
        if (!condition.wait_until(lock, options.shutdown->Deadline(), [this] { return running.empty(); })) {
            return false;
        }
        state = PluginRuntimeState::kStopped;
        return true;
    }

    std::unique_ptr<PluginExecutor> executor;
    PluginRuntimeOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::list<std::shared_ptr<Run>> pending;
    std::list<std::shared_ptr<Run>> running;
    PluginRuntimeState state = PluginRuntimeState::kRunning;
    std::mutex stopMutex;
    std::thread monitor;
};

PluginRuntime::PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(options)))
{
    m_impl->StartMonitor();
}

PluginRuntime::~PluginRuntime()
{
    Stop();
}

void PluginRuntime::CalculateAsync(std::string payloadJson, execution_contract::ExecutionDone done)
{
    const auto impl = m_impl;
    impl->CalculateAsync(std::move(payloadJson), std::move(done));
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
