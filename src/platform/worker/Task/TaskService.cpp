/** @file TaskService.cpp
 * @brief Worker 异步计算与请求生命周期准入
 */
#include "TaskService.h"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "TaskAdmission.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;

struct TaskService::Impl : std::enable_shared_from_this<Impl>
{
    class Permit
    {
    public:
        explicit Permit(std::shared_ptr<Impl> service)
            : m_service(std::move(service))
        {
        }
        Permit(Permit&& other) noexcept
            : m_service(std::move(other.m_service))
        {
        }
        Permit& operator=(Permit&&) = delete;
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        ~Permit()
        {
            if (m_service) {
                std::lock_guard<std::mutex> lock(m_service->mutex);
                m_service->admission.Release();
                m_service->condition.notify_all();
            }
        }

    private:
        std::shared_ptr<Impl> m_service;
    };

    struct Call
    {
        Call(Permit admitted, ExecutionDone completion)
            : permit(std::move(admitted))
            , done(std::move(completion))
        {
        }
        ~Call()
        {
            if (target && reservedFrom) {
                reservedFrom->ReleaseTarget({target->rpcEndpoint, target->instanceId});
            }
        }
        void Complete(ExecutionOutcome result)
        {
            ExecutionDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                completion = std::move(done);
            }
            if (!completion) {
                return;
            }
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("TaskService 完成通知发生异常");
            }
        }
        // 先清理上游捕获，再归还 Permit；局部发起者也持有 Call，覆盖内联完成后的发起尾部。
        PluginService* reservedFrom = nullptr;
        std::optional<worker::PluginTarget> target;
        Permit permit;
        ExecutionDone done;
        std::mutex mutex;
    };

    Impl(TaskServiceOptions options, PluginService& service)
        : plugins(service)
        , admission(options.maxTasks)
    {
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!admission.TryAcquire()) {
            return std::nullopt;
        }
        return std::optional<Permit>(std::in_place, shared_from_this());
    }

    void ExecuteAsync(
        execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline, ExecutionDone done
    )
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        auto permit = TryAcquire();
        if (!permit) {
            done(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Worker 未就绪或并发容量已满"));
            return;
        }
        std::shared_ptr<Call> call;
        try {
            call = std::make_shared<Call>(std::move(*permit), std::move(done));
            if (worker::TimePoint::clock::now() >= deadline) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
                return;
            }
            const auto selection = execution_contract::MakePluginSelection(invocation);
            auto target =
                plugins.ReserveTarget(selection, invocation.request.input.data.size(), invocation.maxResultBytes);
            if (!target) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件")
                );
                return;
            }
            call->reservedFrom = &plugins;
            const auto& reserved = call->target.emplace(std::move(*target));
            plugins.ExecuteAsync(reserved, std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
                call->Complete(std::move(outcome));
            });
        } catch (const std::exception& error) {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
            if (call) {
                call->Complete(std::move(outcome));
            } else {
                done(std::move(outcome));
            }
        }
    }

    void Close()
    {
        std::lock_guard<std::mutex> lock(mutex);
        admission.BeginStop();
    }

    void Stop()
    {
        std::unique_lock<std::mutex> lock(mutex);
        admission.BeginStop();
        condition.wait(lock, [this] { return admission.IsDrained(); });
        admission.FinishStop();
    }

    PluginService& plugins;
    mutable std::mutex mutex;
    std::condition_variable condition;
    TaskAdmission admission;
};

TaskService::TaskService(TaskServiceOptions options, PluginService& plugins)
    : m_impl(std::make_shared<Impl>(std::move(options), plugins))
{
}
TaskService::~TaskService()
{
    Stop();
}

bool TaskService::Start()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.Start();
}

void TaskService::Close()
{
    m_impl->Close();
}
void TaskService::Stop()
{
    m_impl->Stop();
}

void TaskService::ExecuteAsync(
    execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline, ExecutionDone done
)
{
    const auto impl = m_impl;
    impl->ExecuteAsync(std::move(invocation), deadline, std::move(done));
}

TaskServiceState TaskService::GetState() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.State();
}
std::size_t TaskService::ActiveTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.ActiveCount();
}
std::size_t TaskService::MaxTaskCount() const
{
    return m_impl->admission.Capacity();
}
}  // namespace dcp
