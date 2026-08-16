/**
 * @file PluginRuntime.cpp
 * @brief Plugin 进程同步计算运行时实现
 */

#include "PluginRuntime.h"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <utility>

#include <nlohmann/json.hpp>

namespace dcp::plugin {

struct PluginRuntime::Impl
{
    class Permit
    {
    public:
        explicit Permit(Impl* runtime) : m_runtime(runtime) {}
        ~Permit()
        {
            if (m_runtime == nullptr) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(m_runtime->mutex);
                --m_runtime->activeCount;
            }
            m_runtime->condition.notify_all();
        }

        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;

    private:
        Impl* m_runtime;
    };

    Impl(std::unique_ptr<PluginExecutor> runtimeExecutor, PluginRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor)), options(std::move(runtimeOptions))
    {
        options.maxRunning = std::max<std::size_t>(1, options.maxRunning);
    }

    PluginCalculateResult Execute(std::string_view data)
    {
        const nlohmann::json payload = nlohmann::json::parse(data, nullptr, false);
        if (data.empty() || data.size() > options.maxPayloadBytes || payload.is_discarded() || !payload.is_object()) {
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
        Permit permit(this);

        PluginExecuteResult result;
        try {
            result = executor->Execute(data);
        } catch (const std::exception& error) {
            return {PluginCalculateStatus::kFailed, {}, "执行器异常: " + std::string(error.what())};
        } catch (...) {
            return {PluginCalculateStatus::kFailed, {}, "执行器发生未知异常"};
        }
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
        condition.wait(lock, [this]() { return activeCount == 0 && waitingCount == 0; });
        stopped = true;
    }

    std::unique_ptr<PluginExecutor> executor;
    PluginRuntimeOptions options;
    std::mutex mutex;
    std::condition_variable condition;
    std::size_t activeCount = 0;
    std::size_t waitingCount = 0;
    bool stopping = false;
    bool stopped = false;
};

PluginRuntime::PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
    : m_impl(std::make_unique<Impl>(std::move(executor), std::move(options)))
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

const PluginDescriptor& PluginRuntime::Descriptor() const noexcept
{
    return m_impl->executor->Descriptor();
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
