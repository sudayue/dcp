#include "FastAcousticExecutor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include <nlohmann/json.hpp>

#include "FastAcoustic.h"
#include "FastAcousticPlugin/FastAcousticPlugin.h"
#include "FastAcousticResult.h"
#include "ThreadPool.h"
#include "infra/log/Log.h"
#include "plugins/framework/execution/JsonInput.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;

namespace {
bool StopRequested(const PluginExecutionContext& context)
{
    return std::chrono::steady_clock::now() >= context.deadline || (context.stopRequested && context.stopRequested());
}

ExecutionCode StopCode(const PluginExecutionContext& context)
{
    if (std::chrono::steady_clock::now() >= context.deadline) {
        return ExecutionCode::kTimeout;
    }
    return ExecutionCode::kCancelled;
}

ExecutionCode SolverCode(FastAcousticStatus status)
{
    switch (status) {
        case FastAcousticStatus::kSucceeded:
            return ExecutionCode::kSucceeded;
        case FastAcousticStatus::kInvalidArgument:
            return ExecutionCode::kInvalidArgument;
        case FastAcousticStatus::kUnavailable:
            return ExecutionCode::kUnavailable;
        case FastAcousticStatus::kCancelled:
            return ExecutionCode::kCancelled;
        case FastAcousticStatus::kTimeout:
            return ExecutionCode::kTimeout;
        case FastAcousticStatus::kExecutionFailed:
            return ExecutionCode::kExecutionFailed;
    }
    return ExecutionCode::kExecutionFailed;
}

// 仅对 CheckPublicInput 已校验的同一 DOM 读取维度。
std::size_t AxisCount(const nlohmann::json& input, const char* axis, const char* count)
{
    const auto& values = input.at(axis);
    return values.is_array() ? values.size() : values.at(count).get<std::size_t>();
}

std::optional<ExecutorOutcome> CheckPublicInput(
    const nlohmann::json& input, std::size_t maxResultBytes, std::size_t& resultBytes
)
{
    if (!input.is_object()) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "已准备断面物理 JSON 根节点必须为对象");
    }
    if (input.contains("NumThreads")) {
        if (!input.at("NumThreads").is_number_integer() || input.at("NumThreads").get<std::int64_t>() <= 0) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "NumThreads 必须为正整数");
        }
    }
    std::array<std::size_t, 2> counts{};
    constexpr std::array<const char*, 2> kAxes{"RecvDepth", "RecvRange"};
    constexpr std::array<const char*, 2> kCounts{"NRz", "NRr"};
    for (std::size_t index = 0; index < counts.size(); ++index) {
        const auto* axis = kAxes[index];
        const auto* count = kCounts[index];
        if (!input.contains(axis)) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, std::string("物理 JSON 缺少 ") + axis);
        }
        const auto& values = input.at(axis);
        if (values.is_array()) {
            if (values.empty()) {
                return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, std::string(axis) + " 不能为空");
            }
        } else {
            if (!values.is_object() || !values.contains(count) || !values.at(count).is_number_integer()) {
                return ExecutorOutcome::Failed(
                    ExecutionCode::kInvalidArgument, std::string(axis) + " 必须为数组或含整数 " + count + " 的对象"
                );
            }
            const auto number = values.at(count).get<std::int64_t>();
            if (number <= 0 || static_cast<std::uint64_t>(number) > fast_acoustic::kMaxFieldCells) {
                return ExecutorOutcome::Failed(
                    ExecutionCode::kInvalidArgument, std::string(axis) + " 网格数量必须在 1 至 4000000 范围内"
                );
            }
        }
        counts[index] = AxisCount(input, axis, count);
    }
    if (counts[0] > fast_acoustic::kMaxFieldCells / counts[1]) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "TL 网格超过 4000000 个值");
    }
    resultBytes = 32 + counts[0] * counts[1] * sizeof(double);
    if (resultBytes > maxResultBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "请求 TL 网格超过结果额度");
    }
    return std::nullopt;
}

double ElapsedMs(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

struct Timings
{
    enum class Stage
    {
        kNone,
        kParse,
        kSolve,
        kEncode
    };

    const ExecutionRequest& request;
    const PluginExecutionContext& context;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    double parseMs = 0;
    double solveMs = 0;
    double encodeMs = 0;
    std::size_t resultBytes = 0;
    std::uint32_t requestedThreads = 1;
    std::uint32_t actualThreads = 0;
    Stage activeStage = Stage::kNone;
    std::chrono::steady_clock::time_point stageStarted{};

    void Start(Stage stage)
    {
        Finish();
        activeStage = stage;
        stageStarted = std::chrono::steady_clock::now();
    }

    void Finish()
    {
        switch (activeStage) {
            case Stage::kParse:
                parseMs = ElapsedMs(stageStarted);
                break;
            case Stage::kSolve:
                solveMs = ElapsedMs(stageStarted);
                break;
            case Stage::kEncode:
                encodeMs = ElapsedMs(stageStarted);
                break;
            case Stage::kNone:
                break;
        }
        activeStage = Stage::kNone;
    }

    ~Timings()
    {
        Finish();
        INFOLOG(
            "Bellhop 断面耗时：request_id=%s task_id=%s root_task_id=%s "
            "input_parse_ms=%.3f solve_ms=%.3f result_encode_ms=%.3f total_ms=%.3f "
            "input_bytes=%zu result_bytes=%zu requested_threads=%u actual_threads=%u",
            request.requestId.c_str(), context.taskId.c_str(), context.rootTaskId.c_str(), parseMs, solveMs, encodeMs,
            ElapsedMs(started), request.inputData.size(), resultBytes, requestedThreads, actualThreads
        );
    }
};
}  // namespace

FastAcousticExecutor::FastAcousticExecutor(FastAcousticConfiguration configuration)
    : m_configuration(std::move(configuration))
    , m_snapshots(m_configuration.snapshots)
{
    if (m_configuration.maxWorkBytes == 0 || m_configuration.maxWorkBytes > 256 * 1024 * 1024) {
        throw std::invalid_argument("已准备断面单请求工作额度必须在 1 至 256 MiB 范围内");
    }
    if (m_configuration.solverThreads < 1 || m_configuration.solverThreads > 8) {
        throw std::invalid_argument("FastAcoustic 常驻池线程数必须为 1 至 8");
    }
    m_threadPool = std::make_unique<ThreadPool>(m_configuration.solverThreads);
}

FastAcousticExecutor::~FastAcousticExecutor() = default;

ExecutorOutcome FastAcousticExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    Timings timings{request, context};
    // 宿主固定 max_running=1；独占锁同时防止直接消费者绕过该实例约束。
    std::unique_lock<std::mutex> executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock()) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本实例已有 Bellhop 断面在执行");
    }
    if (request.operation != fast_acoustic_plugin::kFastAcousticOperation ||
        request.inputEncoding != PayloadEncoding::kJson) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "已准备断面操作或输入编码不匹配");
    }
    if (request.inputData.size() > fast_acoustic_plugin::kMaxFastAcousticInputBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "物理 JSON 正文超过 60 MiB");
    }
    if (StopRequested(context)) {
        return ExecutorOutcome::Failed(StopCode(context), "断面解析前已停止");
    }
    const auto receivedBytes = request.inputData.capacity() + 1;
    if (receivedBytes >= m_configuration.maxWorkBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "收到正文 capacity 耗尽工作额度");
    }
    static_cast<void>(m_snapshots.TrySubmit(request.requestId, request.inputData, request.inputEncoding));
    try {
        timings.Start(Timings::Stage::kParse);
        const auto remainingWorkBytes = m_configuration.maxWorkBytes - receivedBytes;
        auto parsed = ParseJsonInput(request.inputData, remainingWorkBytes, context);
        auto& input = parsed.value;
        const auto publicationMaximum = std::min(context.maxResultSize, fast_acoustic::kMaxFieldResultBytes);
        std::size_t requiredResultBytes = 0;
        if (auto failure = CheckPublicInput(input, publicationMaximum, requiredResultBytes)) {
            return std::move(*failure);
        }
        const auto requestedThreads = input.value("NumThreads", std::int64_t(1));
        timings.requestedThreads = static_cast<std::uint32_t>(
            std::min<std::int64_t>(requestedThreads, std::numeric_limits<std::uint32_t>::max())
        );
        // 实例固定池容量和本次 Runtime 配额共同限制请求线程，不修改调试原文。
        input["NumThreads"] = std::min<std::size_t>(
            static_cast<std::size_t>(requestedThreads), std::min(context.allowedThreads, m_configuration.solverThreads)
        );
        if (input["NumThreads"].get<std::size_t>() == 0) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本次执行没有求解线程配额");
        }
        timings.Finish();
        if (StopRequested(context)) {
            return ExecutorOutcome::Failed(StopCode(context), "断面求解前已停止");
        }
        timings.Start(Timings::Stage::kSolve);
        FastAcousticControl control;
        control.cancelRequested = context.stopRequested;
        control.deadline = context.deadline;
        control.maxWorkBytes = remainingWorkBytes;
        FastAcousticLocalResult solved;
        std::string message;
        const auto status = FastAcousticLocal(input, *m_threadPool, control, solved, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return ExecutorOutcome::Failed(SolverCode(status), std::move(message));
        }
        fast_acoustic::FastAcousticResult result{solved.NRz, solved.NRr, solved.NumThreads, std::move(solved.TLout)};
        timings.Finish();
        timings.actualThreads = result.NumThreads;
        if (StopRequested(context)) {
            return ExecutorOutcome::Failed(StopCode(context), "断面编码前已停止");
        }
        // 原核已释放模型和临时工作，只保留 DOM、结果及编码；二进制结果预留由原核共同预算。
        timings.Start(Timings::Stage::kEncode);
        const auto resultCapacity = result.TLout.capacity() * sizeof(double);
        if (parsed.reservedBytes > remainingWorkBytes || resultCapacity > remainingWorkBytes - parsed.reservedBytes ||
            requiredResultBytes + 1 > remainingWorkBytes - parsed.reservedBytes - resultCapacity) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "原核结果及最终编码超过实际剩余工作额度");
        }
        if (result.NRz != AxisCount(input, "RecvDepth", "NRz") || result.NRr != AxisCount(input, "RecvRange", "NRr")) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "原核返回维度与请求不一致");
        }
        auto encoded = fast_acoustic::EncodeFastAcousticResult(result, publicationMaximum);
        if (const auto* failure = std::get_if<fast_acoustic::FastAcousticEncodingFailure>(&encoded)) {
            return ExecutorOutcome::Failed(
                failure->code == fast_acoustic::FastAcousticEncodingFailureCode::kCapacity
                    ? ExecutionCode::kUnavailable
                    : ExecutionCode::kExecutionFailed,
                failure->message
            );
        }
        auto bytes = std::get<std::string>(std::move(encoded));
        if (bytes.capacity() + 1 > remainingWorkBytes - parsed.reservedBytes - resultCapacity) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "最终编码 capacity 超过实际剩余工作额度");
        }
        if (bytes.size() != requiredResultBytes) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "原核返回网格与请求不一致");
        }
        timings.Finish();
        timings.resultBytes = bytes.size();
        return ExecutorOutcome::Succeeded(std::move(bytes));
    } catch (const JsonInputError& error) {
        return ExecutorOutcome::Failed(error.code, error.what());
    } catch (const nlohmann::json::exception& error) {
        return ExecutorOutcome::Failed(
            ExecutionCode::kInvalidArgument, std::string("物理 JSON 字段无效：") + error.what()
        );
    } catch (const std::bad_alloc&) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Bellhop 断面内存分配失败");
    } catch (const std::exception& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, error.what());
    }
}

bool FastAcousticExecutor::Drain(std::chrono::steady_clock::time_point deadline)
{
    const auto poolDrained = m_threadPool->CloseAndDrainUntil(deadline);
    const auto snapshotsDrained = m_snapshots.Drain(deadline);
    return poolDrained && snapshotsDrained;
}
}  // namespace dcp::plugin
