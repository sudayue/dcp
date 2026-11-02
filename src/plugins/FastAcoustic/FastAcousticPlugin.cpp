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
#include <variant>

#include <nlohmann/json.hpp>

#include "AcousticExecutor.h"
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

plugin::InputSnapshotOptions MakeSnapshotOptions(const Configuration& configuration)
{
    plugin::InputSnapshotOptions options;
    options.directory = configuration.snapshotDirectory;
    options.enabled = true;
    options.queueBytes = 64 * 1024 * 1024;
    options.diskBytes = 1024 * 1024 * 1024;
    options.retention = std::chrono::hours(1);
    return options;
}

bool StopRequested(const PluginExecutionContext& context)
{
    return std::chrono::steady_clock::now() >= context.deadline || context.StopRequested();
}

ExecutionCode StopCode(const PluginExecutionContext& context)
{
    if (std::chrono::steady_clock::now() >= context.deadline) {
        return ExecutionCode::kTimeout;
    }
    return ExecutionCode::kCancelled;
}

ExecutionCode MapExecutionCode(AcousticExecutionCode code)
{
    switch (code) {
        case AcousticExecutionCode::kInvalidArgument:
            return ExecutionCode::kInvalidArgument;
        case AcousticExecutionCode::kUnavailable:
            return ExecutionCode::kUnavailable;
        case AcousticExecutionCode::kExecutionFailed:
            return ExecutionCode::kExecutionFailed;
        case AcousticExecutionCode::kCancelled:
            return ExecutionCode::kCancelled;
        case AcousticExecutionCode::kTimeout:
            return ExecutionCode::kTimeout;
    }
    return ExecutionCode::kExecutionFailed;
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
    double solveMs = 0;
    double encodeMs = 0;
    std::size_t inputBytes = request.Input().size();
    std::size_t resultBytes = 0;
    std::uint32_t actualThreads = 0;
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
            request.requestId.c_str(), context.taskId.c_str(), context.rootTaskId.c_str(), parseMs, solveMs, encodeMs,
            ElapsedMs(started), inputBytes, resultBytes, actualThreads
        );
    }
};

PluginContract MakeContract()
{
    return {
        {"dcp.acoustic", DCP_FAST_ACOUSTIC_PLUGIN_VERSION},
        {{std::string(kOperation),
          PayloadEncoding::kJson,
          PayloadEncoding::kBinary,
          {PayloadEncoding::kJson, PayloadEncoding::kBinary}}}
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
    , m_configuration(std::move(configuration))
{
}

FastAcousticPlugin::~FastAcousticPlugin() = default;

bool FastAcousticPlugin::InitializeResources(const plugin::PluginExecutionConfig& configuration, std::string& error)
{
    error.clear();
    if (m_executor || m_snapshots) {
        error = "FastAcoustic 本代资源已初始化或已开始初始化";
        return false;
    }
    if (m_configuration.snapshotDirectory.empty()) {
        error = "snapshot_directory 必须为非空的实例独占目录";
        return false;
    }
    if (configuration.maxActiveExecutions < 1 || configuration.maxActiveExecutions > m_configuration.maxRunning) {
        error = "FastAcoustic 活动容量必须为正且不超过本实例 max_running";
        return false;
    }
    m_executor = std::make_unique<AcousticExecutor>(configuration.maxActiveExecutions);
    m_snapshots = std::make_unique<plugin::InputSnapshotWriter>(MakeSnapshotOptions(m_configuration));
    return true;
}

bool FastAcousticPlugin::DrainResourcesUntil(std::chrono::steady_clock::time_point deadline)
{
    const bool executorDrained = !m_executor || m_executor->DrainUntil(deadline);
    const bool snapshotsDrained = !m_snapshots || m_snapshots->Drain(deadline);
    return executorDrained && snapshotsDrained;
}

ExecutorOutcome FastAcousticPlugin::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    Timings timings{request, context};
    if (!m_executor || !m_snapshots) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学插件资源尚未初始化");
    }
    if (StopRequested(context)) {
        return ExecutorOutcome::Failed(StopCode(context), "声学解析前已停止");
    }
    static_cast<void>(m_snapshots->TrySubmit(request.requestId, request.Input(), PayloadEncoding::kJson));
    try {
        timings.parseStarted = std::chrono::steady_clock::now();
        auto input = ParseJsonInput(request.Input(), context);
        request.ReleaseInput();
        timings.FinishParse();
        AcousticExecutionOptions options;
        if (request.selectedOutputEncoding == PayloadEncoding::kBinary)
            options.outputEncoding = AcousticResultEncoding::kBinary;
        else if (request.selectedOutputEncoding == PayloadEncoding::kJson)
            options.outputEncoding = AcousticResultEncoding::kJson;
        else
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "声学本次输出编码不受支持");
        options.allowedThreads = context.allowedThreads;
        options.maxResultBytes = std::min(context.maxResultSize, kMaxResultBytes);
        options.deadline = context.deadline;
        options.stopRequested = [&context] { return context.StopRequested(); };
        auto result = m_executor->Execute(std::move(input), options);
        timings.actualThreads = result.actualThreads;
        timings.solveMs = result.solveMs;
        timings.encodeMs = result.encodeMs;
        if (auto* failure = std::get_if<AcousticExecutionFailure>(&result.value)) {
            return ExecutorOutcome::Failed(MapExecutionCode(failure->code), std::move(failure->message));
        }
        auto bytes = std::get<std::string>(std::move(result.value));
        timings.resultBytes = bytes.size();
        return ExecutorOutcome::Succeeded(std::move(bytes));
    } catch (const JsonInputError& error) {
        return ExecutorOutcome::Failed(error.code, error.what());
    } catch (const std::bad_alloc&) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Bellhop 断面内存分配失败");
    } catch (const std::exception& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, error.what());
    }
}
}  // namespace dcp::fast_acoustic_plugin
