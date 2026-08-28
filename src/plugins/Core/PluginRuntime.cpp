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
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"

namespace dcp::plugin {

struct PluginRuntime::Impl : std::enable_shared_from_this<Impl>
{
    Impl(std::unique_ptr<PluginExecutor> runtimeExecutor, PluginRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor)), options(std::move(runtimeOptions))
    {
        options.maxRunning = std::max<std::size_t>(1, options.maxRunning);
    }

    PluginCalculateResult Execute(std::string_view data)
    {
        // 零成本边界检查先行：超限载荷不付出完整 JSON 解析开销
        if (data.empty() || data.size() > options.maxPayloadBytes) {
            return {PluginCalculateStatus::kInvalidArgument, {}, "输入必须是大小受限的 JSON object"};
        }
        const nlohmann::json payload = nlohmann::json::parse(data, nullptr, false);
        if (payload.is_discarded() || !payload.is_object()) {
            return {PluginCalculateStatus::kInvalidArgument, {}, "输入必须是大小受限的 JSON object"};
        }

        {
            std::unique_lock<std::mutex> lock(mutex);
            if (stopping || activeCount + waitingCount >= options.maxRunning + options.maxQueued) {
                return {PluginCalculateStatus::kUnavailable, {}, stopping ? "Runtime 正在停止" : "执行队列已满"};
            }
            ++waitingCount;
            condition.wait(lock, [this]() { return stopping || activeCount < options.maxRunning; });
            --waitingCount;
            if (stopping) {
                condition.notify_all();
                return {PluginCalculateStatus::kUnavailable, {}, "Runtime 正在停止"};
            }
            ++activeCount;
        }

        if (options.executionTimeout <= std::chrono::milliseconds::zero()) {
            return ExecuteWithoutWatchdog(data);
        }
        return ExecuteWithWatchdog(data);
    }

    PluginCalculateResult ExecuteWithoutWatchdog(std::string_view data)
    {
        PluginCalculateResult mapped;
        try {
            mapped = MapResult(executor->Execute(data));
        } catch (const std::exception& error) {
            mapped = {PluginCalculateStatus::kFailed, {}, "执行器异常: " + std::string(error.what())};
        } catch (...) {
            mapped = {PluginCalculateStatus::kFailed, {}, "执行器发生未知异常"};
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            --activeCount;
        }
        condition.notify_all();
        return mapped;
    }

    PluginCalculateResult ExecuteWithWatchdog(std::string_view data)
    {
        struct ExecutionOutcome
        {
            PluginExecuteResult result;
            std::exception_ptr exception;
            bool done = false;
            // 看门狗超时后由等待线程置位；执行线程据此把槽位归还到 abandonedCount
            bool abandoned = false;
        };
        const auto outcome = std::make_shared<ExecutionOutcome>();
        const auto payload = std::string(data);
        // 执行线程持有 Impl 共享所有权：被放弃后 Impl 与执行器存活至执行真正结束
        std::thread worker([self = shared_from_this(), payload, outcome]() {
            try {
                outcome->result = self->executor->Execute(payload);
            } catch (...) {
                outcome->exception = std::current_exception();
            }
            std::lock_guard<std::mutex> lock(self->mutex);
            outcome->done = true;
            if (outcome->abandoned) {
                --self->abandonedCount;
            } else {
                --self->activeCount;
            }
            self->condition.notify_all();
        });

        bool timedOut = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            const bool finished =
                condition.wait_for(lock, options.executionTimeout, [&outcome]() { return outcome->done; });
            if (!finished) {
                outcome->abandoned = true;
                ++abandonedCount;
                --activeCount;
                timedOut = true;
            }
        }
        if (timedOut) {
            worker.detach();
            WARNLOG("执行超时，放弃执行线程（插件可能挂死）: instance=%s timeout_ms=%d", options.instanceId.c_str(),
                    static_cast<int>(options.executionTimeout.count()));
            return {PluginCalculateStatus::kFailed,
                    {},
                    "执行超时（框架看门狗 " + std::to_string(options.executionTimeout.count()) + "ms）"};
        }
        worker.join();

        if (outcome->exception != nullptr) {
            try {
                std::rethrow_exception(outcome->exception);
            } catch (const std::exception& error) {
                return {PluginCalculateStatus::kFailed, {}, "执行器异常: " + std::string(error.what())};
            } catch (...) {
                return {PluginCalculateStatus::kFailed, {}, "执行器发生未知异常"};
            }
        }
        return MapResult(std::move(outcome->result));
    }

    PluginCalculateResult MapResult(PluginExecuteResult result) const
    {
        if (!result.success) {
            return {PluginCalculateStatus::kFailed, {}, result.errorMessage.empty() ? "执行失败" : result.errorMessage};
        }
        const nlohmann::json output = nlohmann::json::parse(result.resultJson, nullptr, false);
        if (result.resultJson.size() > options.maxResultBytes || output.is_discarded() || !output.is_object()) {
            return {PluginCalculateStatus::kFailed, {}, "执行结果必须是大小受限的 JSON object"};
        }
        return {PluginCalculateStatus::kSuccess, std::move(result.resultJson), "ok"};
    }

    void Shutdown()
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (stopped) {
            return;
        }
        stopping = true;
        condition.notify_all();
        condition.wait(lock, [this]() { return waitingCount == 0 && activeCount == 0; });
        stopped = true;
        if (abandonedCount > 0) {
            // 被放弃的执行线程持有 Impl 共享所有权，完成后自行回收，进程可安全退出
            WARNLOG("Runtime 停止时仍有 %zu 个被超时放弃的执行线程未返回", abandonedCount);
        }
    }

    std::unique_ptr<PluginExecutor> executor;
    PluginRuntimeOptions options;
    std::mutex mutex;
    std::condition_variable condition;
    std::size_t activeCount = 0;
    std::size_t waitingCount = 0;
    // 已被看门狗放弃、仍在执行的线程数：不参与 Stop 等待，避免挂死插件阻塞停机
    std::size_t abandonedCount = 0;
    bool stopping = false;
    bool stopped = false;
};

PluginRuntime::PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(options)))
{
}

PluginRuntime::~PluginRuntime()
{
    Stop();
}

PluginCalculateResult PluginRuntime::Calculate(std::string_view data)
{
    return m_impl->Execute(data);
}

const PluginIdentity& PluginRuntime::Identity() const noexcept
{
    return m_impl->executor->Identity();
}

void PluginRuntime::Stop()
{
    m_impl->Shutdown();
}

const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_impl->options.instanceId;
}

}  // namespace dcp::plugin
