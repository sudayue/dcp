/**
 * @file TaskService.cpp
 * @brief Worker 同步计算与本地容量门禁实现
 */

#include "TaskService.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "TaskAdmission.h"

namespace dcp {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionCommand;
using execution_contract::ExecutionOutcome;

struct TaskService::Impl
{
    class Permit
    {
    public:
        explicit Permit(Impl* service) : m_service(service) {}
        ~Permit()
        {
            if (m_service == nullptr) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(m_service->mutex);
                m_service->admission.Release();
            }
            m_service->condition.notify_all();
        }

        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;

    private:
        Impl* m_service;
    };

    Impl(TaskServiceOptions serviceOptions, PluginService& pluginService)
        : plugins(pluginService), admission(serviceOptions.maxTasks)
    {
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!admission.TryAcquire()) {
            return std::nullopt;
        }
        return std::optional<Permit>(std::in_place, this);
    }

    ExecutionOutcome Calculate(const ExecutionCommand& command)
    {
        // Permit 先于解析取得：计算槽限流必须覆盖 DOM 解析阶段，否则超大输入
        // 可在不占槽的情况下耗尽内存与 CPU；解析失败时 Permit 由 RAII 自动释放
        auto permit = TryAcquire();
        if (!permit.has_value()) {
            return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Worker 并发容量已满");
        }
        const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
        if (payload.is_discarded() || !payload.is_object()) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "JSON payload 无效");
        }
        const auto target = plugins.Select(command.target);
        if (!target.has_value()) {
            return ExecutionOutcome::Failed(ExecutionCode::kNotFound, "route_key 没有可用 Plugin");
        }
        return plugins.Calculate(*target, command.payloadJson);
    }

    void Stop()
    {
        std::unique_lock<std::mutex> lock(mutex);
        admission.BeginStop();
        condition.wait(lock, [this]() { return admission.IsDrained(); });
        admission.FinishStop();
        condition.notify_all();
    }

    PluginService& plugins;
    // 容量门禁使用 std 同步原语家族（与下方 condition_variable 同族），不依赖 bthread 调度
    mutable std::mutex mutex;
    std::condition_variable condition;
    TaskAdmission admission;
};

TaskService::TaskService(TaskServiceOptions options, PluginService& plugins)
    : m_impl(std::make_unique<Impl>(std::move(options), plugins))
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

void TaskService::Stop()
{
    m_impl->Stop();
}

ExecutionOutcome TaskService::Calculate(const ExecutionCommand& command)
{
    return m_impl->Calculate(command);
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
