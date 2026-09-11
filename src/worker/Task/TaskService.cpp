/**
 * @file TaskService.cpp
 * @brief Worker 同步计算与本地容量门禁实现
 */

#include "TaskService.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"

namespace dcp {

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
                --m_service->activeTasks;
            }
            m_service->condition.notify_all();
        }

        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;

    private:
        Impl* m_service;
    };

    Impl(TaskServiceOptions serviceOptions, PluginService& pluginService)
        : options(std::move(serviceOptions)), plugins(pluginService)
    {
        options.maxTasks = std::max<std::size_t>(1, options.maxTasks);
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        const TaskServiceState current = state.load(std::memory_order_acquire);
        if (current != TaskServiceState::kRunning || activeTasks >= options.maxTasks) {
            return std::nullopt;
        }
        ++activeTasks;
        return std::optional<Permit>(std::in_place, this);
    }

    TaskCalculateResult Calculate(const TaskCalculateCommand& command)
    {
        const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
        if (!IsValidRouteKey(command.routeKey) || payload.is_discarded() || !payload.is_object()) {
            return {{ResultCode::kInvalidArgument, "route_key 或 JSON payload 无效"}, {}};
        }
        auto permit = TryAcquire();
        if (!permit.has_value()) {
            return {{ResultCode::kUnavailable, "Worker 并发容量已满"}, {}};
        }
        const auto target = plugins.Select(command.routeKey);
        if (!target.has_value()) {
            return {{ResultCode::kNotFound, "route_key 没有可用 Plugin"}, {}};
        }
        const PluginCalculationResult result = plugins.Calculate(*target, command.payloadJson);
        if (result.status == PluginRpcStatus::kSucceeded) {
            return {{ResultCode::kOk, "计算成功"}, result.resultJson};
        }
        if (result.status == PluginRpcStatus::kTransportFailure || result.status == PluginRpcStatus::kUnavailable ||
            result.status == PluginRpcStatus::kInstanceMismatch) {
            return {{ResultCode::kUnavailable, result.errorMessage}, {}};
        }
        if (result.status == PluginRpcStatus::kTimeout) {
            // 超时实例未被摘除，对北向同样返回可重试的不可用语义
            return {{ResultCode::kUnavailable, result.errorMessage}, {}};
        }
        return {{ResultCode::kInternalError, result.errorMessage}, {}};
    }

    void Stop()
    {
        TaskServiceState current = state.load();
        while (current != TaskServiceState::kStopping && current != TaskServiceState::kStopped &&
               !state.compare_exchange_weak(current, TaskServiceState::kStopping)) {
        }
        if (current == TaskServiceState::kStopped) {
            return;
        }
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [this]() { return activeTasks == 0; });
        state.store(TaskServiceState::kStopped, std::memory_order_release);
        condition.notify_all();
    }

    TaskServiceOptions options;
    PluginService& plugins;
    // 容量门禁使用 std 同步原语家族（与下方 condition_variable 同族），不依赖 bthread 调度
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::atomic<TaskServiceState> state{TaskServiceState::kCreated};
    std::size_t activeTasks = 0;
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
    TaskServiceState expected = TaskServiceState::kCreated;
    return m_impl->state.compare_exchange_strong(expected, TaskServiceState::kRunning) ||
           expected == TaskServiceState::kRunning;
}

void TaskService::Stop()
{
    m_impl->Stop();
}

TaskCalculateResult TaskService::Calculate(const TaskCalculateCommand& command)
{
    return m_impl->Calculate(command);
}

TaskServiceState TaskService::GetState() const
{
    return m_impl->state.load();
}

std::size_t TaskService::ActiveTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->activeTasks;
}

std::size_t TaskService::MaxTaskCount() const
{
    return m_impl->options.maxTasks;
}

}  // namespace dcp
