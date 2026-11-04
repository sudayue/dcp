#include "FastAcousticPlugin.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "FastAcoustic.h"
#include "ThreadPool.h"
#include "infra/log/Log.h"
#include "plugins/framework/api/PluginExecutionConfig.h"
#include "plugins/framework/input/InputSnapshotWriter.h"
#include "plugins/framework/input/JsonInput.h"

namespace dcp::fast_acoustic_plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;
using plugin::ExecutionRequest;
using plugin::ExecutorOutcome;
using plugin::JsonInputError;
using plugin::PluginExecutionContext;

constexpr std::string_view kOperation = "calculate";
constexpr std::size_t kMaxInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kMaxResultBytes = 256 * 1024 * 1024;

plugin::InputSnapshotOptions MakeSnapshotOptions(const std::filesystem::path& directory)
{
    plugin::InputSnapshotOptions options;
    options.directory = directory;
    options.enabled = true;
    options.queueBytes = 64 * 1024 * 1024;
    options.diskBytes = 1024 * 1024 * 1024;
    options.retention = std::chrono::hours(1);
    return options;
}

class ExecutionStopped final : public std::exception
{
public:
    explicit ExecutionStopped(ExecutionCode code)
        : m_code(code)
    {
    }
    ExecutionCode Code() const noexcept { return m_code; }
    const char* what() const noexcept override { return "声学执行已停止"; }

private:
    ExecutionCode m_code;
};

std::optional<ExecutionCode> StopCode(const PluginExecutionContext& context)
{
    if (std::chrono::steady_clock::now() >= context.deadline)
        return ExecutionCode::kTimeout;
    if (context.StopRequested())
        return ExecutionCode::kCancelled;
    return std::nullopt;
}

double ElapsedMs(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

struct Timings
{
    const ExecutionRequest& request;
    const PluginExecutionContext& context;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    double parseMs = 0;
    FastAcousticRunStatistics algorithm{};
    std::size_t inputBytes = request.Input().size();
    std::size_t resultBytes = 0;
    std::optional<std::chrono::steady_clock::time_point> parseStarted = std::nullopt;

    void FinishParse()
    {
        if (parseStarted) {
            parseMs = ElapsedMs(*parseStarted);
            parseStarted.reset();
        }
    }

    ~Timings()
    {
        FinishParse();
        INFOLOG(
            "Bellhop 断面耗时：request_id=%s task_id=%s root_task_id=%s "
            "input_parse_ms=%.3f solve_ms=%.3f result_encode_ms=%.3f total_ms=%.3f "
            "input_bytes=%zu result_bytes=%zu actual_threads=%u",
            request.requestId.c_str(), context.taskId.c_str(), context.rootTaskId.c_str(), parseMs, algorithm.solveMs,
            algorithm.encodeMs, ElapsedMs(started), inputBytes, resultBytes, algorithm.actualThreads
        );
    }
};

PluginContract MakeContract()
{
    return {
        {std::string(kPluginId), DCP_FAST_ACOUSTIC_PLUGIN_VERSION},
        {{std::string(kOperation), PayloadEncoding::kJson, PayloadEncoding::kBinary, {PayloadEncoding::kBinary}}}
    };
}

PluginPublishedLimits MakePublishedLimits(std::size_t maxRunning)
{
    if (maxRunning == 0 || maxRunning > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("max_running 必须为原核线程计数可表示的正整数");
    }
    return {maxRunning, 63, 64 * 1024 * 1024, kMaxInputBytes, kMaxResultBytes};
}
}  // namespace

FastAcousticPlugin::FastAcousticPlugin(Configuration configuration, std::string displayName)
    : Plugin(MakeContract(), std::move(displayName), MakePublishedLimits(configuration.maxRunning))
    , m_snapshotDirectory(std::move(configuration.snapshotDirectory))
{
}

FastAcousticPlugin::~FastAcousticPlugin() = default;

bool FastAcousticPlugin::InitializeResources(const plugin::PluginExecutionConfig& configuration, std::string& error)
{
    error.clear();
    if (m_pool || m_snapshots) {
        error = "FastAcoustic 本代资源已初始化或已开始初始化";
        return false;
    }
    if (m_snapshotDirectory.empty()) {
        error = "snapshot_directory 必须为非空的实例独占目录";
        return false;
    }
    if (configuration.maxActiveExecutions < 1 ||
        configuration.maxActiveExecutions > PublishedLimits().maxActiveExecutions) {
        error = "FastAcoustic 活动容量必须为正且不超过本实例 max_running";
        return false;
    }
    m_pool = std::make_unique<ThreadPool>(configuration.maxActiveExecutions);
    m_snapshots = std::make_unique<plugin::InputSnapshotWriter>(MakeSnapshotOptions(m_snapshotDirectory));
    return true;
}

bool FastAcousticPlugin::DrainResourcesUntil(std::chrono::steady_clock::time_point deadline)
{
    const bool poolDrained = !m_pool || m_pool->CloseAndDrainUntil(deadline);
    const bool snapshotsDrained = !m_snapshots || m_snapshots->Drain(deadline);
    return poolDrained && snapshotsDrained;
}

ExecutorOutcome FastAcousticPlugin::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    Timings timings{request, context};
    if (!m_pool || !m_snapshots) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学插件资源尚未初始化");
    }
    if (const auto stopped = StopCode(context)) {
        return ExecutorOutcome::Failed(*stopped, "声学解析前已停止");
    }
    static_cast<void>(m_snapshots->TrySubmit(request.requestId, request.Input(), PayloadEncoding::kJson));
    try {
        timings.parseStarted = std::chrono::steady_clock::now();
        auto input = ParseJsonInput(request.Input(), context);
        request.ReleaseInput();
        timings.FinishParse();
        const auto checkpoint = [&context] {
            if (const auto stopped = StopCode(context))
                throw ExecutionStopped(*stopped);
        };
        checkpoint();
        const auto threads = std::min(context.allowedThreads, m_pool->Size());
        if (threads == 0)
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本次执行没有求解线程配额");
        // 不把 null 改造成对象；非对象根仍交由算法入口拒绝。
        if (input.is_object())
            input["NumThreads"] = threads;
        const FastAcousticOutputOptions options{context.maxResultSize, checkpoint};
        auto bytes = FastAcousticBinary(input, *m_pool, options, timings.algorithm);
        timings.resultBytes = bytes.size();
        return ExecutorOutcome::Succeeded(std::move(bytes));
    } catch (const ExecutionStopped& error) {
        return ExecutorOutcome::Failed(error.Code(), error.what());
    } catch (const JsonInputError& error) {
        return ExecutorOutcome::Failed(error.code, error.what());
    } catch (const nlohmann::json::exception& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, error.what());
    } catch (const std::invalid_argument& error) {
        const auto code =
            timings.algorithm.encodingStarted ? ExecutionCode::kExecutionFailed : ExecutionCode::kInvalidArgument;
        return ExecutorOutcome::Failed(code, error.what());
    } catch (const std::bad_alloc&) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Bellhop 断面内存分配失败");
    } catch (const std::length_error& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, error.what());
    } catch (const std::exception& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, error.what());
    }
}
}  // namespace dcp::fast_acoustic_plugin
