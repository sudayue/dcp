#include "FastAcousticPlugin.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "FastAcoustic.h"
#include "ThreadPool.h"
#include "infra/log/Log.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/execution/InputSnapshotWriter.h"
#include "plugins/framework/execution/JsonInput.h"

namespace dcp::fast_acoustic_plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;
using plugin::ExecutionRequest;
using plugin::ExecutorOutcome;
using plugin::InputSnapshotWriter;
using plugin::JsonInputError;
using plugin::PluginExecutionContext;
using plugin::PluginExecutor;

constexpr std::string_view kOperation = "calculate";
constexpr std::size_t kMaxInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kMaxResultBytes = 32 * 1024 * 1024;
constexpr std::size_t kMaxWorkBytes = 256 * 1024 * 1024;
constexpr std::size_t kMaxFieldCells = 4000000;
constexpr std::size_t kFieldHeaderSize = 32;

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

constexpr std::uint16_t kWireVersion = 1;
constexpr std::uint16_t kScalarBinary64 = 1;
constexpr std::size_t kScalarSize = 8;
static_assert(
    sizeof(double) == kScalarSize && std::numeric_limits<double>::is_iec559, "BTL1 需要 IEEE754 binary64 double"
);

void WriteUnsigned(std::string& bytes, std::size_t offset, std::uint64_t value, std::size_t width)
{
    for (std::size_t index = 0; index < width; ++index) {
        bytes[offset + index] = static_cast<char>(value & 0xffU);
        value >>= 8U;
    }
}

ExecutorOutcome EncodeResult(const FastAcousticLocalResult& result, std::size_t maxBytes)
{
    if (result.NRz == 0 || result.NRr == 0 || result.NumThreads == 0) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "BTL1 维度及实际线程数必须为正");
    }
    const auto cells = static_cast<std::uint64_t>(result.NRz) * result.NRr;
    if (cells > kMaxFieldCells) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "BTL1 网格超过单场单元数上限");
    }
    const auto totalBytes = kFieldHeaderSize + static_cast<std::size_t>(cells) * kScalarSize;
    if (totalBytes > std::min(maxBytes, kMaxResultBytes)) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "BTL1 完整正文超过结果字节额度");
    }
    if (result.TLout.size() != (totalBytes - kFieldHeaderSize) / kScalarSize) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "BTL1 TLout 长度与网格维度不一致");
    }
    if (!std::all_of(result.TLout.begin(), result.TLout.end(), [](double value) { return std::isfinite(value); })) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "BTL1 TLout 含非有限数值");
    }
    std::string bytes(totalBytes, '\0');
    bytes.replace(0, 4, "BTL1");
    WriteUnsigned(bytes, 4, kWireVersion, 2);
    WriteUnsigned(bytes, 6, kFieldHeaderSize, 2);
    WriteUnsigned(bytes, 8, result.NRz, 4);
    WriteUnsigned(bytes, 12, result.NRr, 4);
    WriteUnsigned(bytes, 16, result.NumThreads, 4);
    WriteUnsigned(bytes, 20, kScalarBinary64, 2);
    WriteUnsigned(bytes, 22, 0, 2);
    WriteUnsigned(bytes, 24, totalBytes - kFieldHeaderSize, 8);
    for (std::size_t index = 0; index < result.TLout.size(); ++index) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &result.TLout[index], kScalarSize);
        WriteUnsigned(bytes, kFieldHeaderSize + index * kScalarSize, bits, kScalarSize);
    }
    return ExecutorOutcome::Succeeded(std::move(bytes));
}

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
            if (number <= 0 || static_cast<std::uint64_t>(number) > kMaxFieldCells) {
                return ExecutorOutcome::Failed(
                    ExecutionCode::kInvalidArgument, std::string(axis) + " 网格数量必须在 1 至 4000000 范围内"
                );
            }
        }
        counts[index] = AxisCount(input, axis, count);
    }
    if (counts[0] > kMaxFieldCells / counts[1]) {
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

/** @brief 公开单断面 Compute；只负责有界解析、原核求解、编码和诊断。 */
class Executor final : public PluginExecutor
{
public:
    explicit Executor(Configuration configuration);
    ~Executor() override;
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;
    /** @brief Runtime 实际退出后关闭池及 IO；失败时本代对象须继续保活。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    Configuration m_configuration;
    std::unique_ptr<ThreadPool> m_threadPool;
    InputSnapshotWriter m_snapshots;
    std::mutex m_executionMutex;
};

Executor::Executor(Configuration configuration)
    : m_configuration(std::move(configuration))
    , m_snapshots(MakeSnapshotOptions(m_configuration))
{
    m_threadPool = std::make_unique<ThreadPool>(m_configuration.solverThreads);
}

Executor::~Executor() = default;

ExecutorOutcome Executor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    Timings timings{request, context};
    // 宿主固定 max_running=1；独占锁同时防止直接消费者绕过该实例约束。
    std::unique_lock<std::mutex> executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock()) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本实例已有 Bellhop 断面在执行");
    }
    if (request.operation != kOperation || request.inputEncoding != PayloadEncoding::kJson) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "已准备断面操作或输入编码不匹配");
    }
    if (request.inputData.size() > kMaxInputBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "物理 JSON 正文超过 60 MiB");
    }
    if (StopRequested(context)) {
        return ExecutorOutcome::Failed(StopCode(context), "断面解析前已停止");
    }
    const auto receivedBytes = request.inputData.capacity() + 1;
    if (receivedBytes >= kMaxWorkBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "收到正文 capacity 耗尽工作额度");
    }
    static_cast<void>(m_snapshots.TrySubmit(request.requestId, request.inputData, request.inputEncoding));
    try {
        timings.Start(Timings::Stage::kParse);
        const auto remainingWorkBytes = kMaxWorkBytes - receivedBytes;
        auto parsed = ParseJsonInput(request.inputData, remainingWorkBytes, context);
        auto& input = parsed.value;
        const auto publicationMaximum = std::min(context.maxResultSize, kMaxResultBytes);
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
        FastAcousticLocalResult result;
        std::string message;
        const auto status = FastAcousticLocal(input, *m_threadPool, control, result, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return ExecutorOutcome::Failed(SolverCode(status), std::move(message));
        }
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
        auto encoded = EncodeResult(result, publicationMaximum);
        if (!encoded.IsSucceeded()) {
            return encoded;
        }
        auto bytes = std::move(encoded).TakeResultData();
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

bool Executor::Drain(std::chrono::steady_clock::time_point deadline)
{
    const auto poolDrained = m_threadPool->CloseAndDrainUntil(deadline);
    const auto snapshotsDrained = m_snapshots.Drain(deadline);
    return poolDrained && snapshotsDrained;
}
}  // namespace

PluginDefinition Descriptor(std::string digest)
{
    PluginDefinition descriptor;
    std::string version = DCP_FAST_ACOUSTIC_PLUGIN_VERSION;
    if (!digest.empty()) {
        // 同一工程版本的不同二进制也是不同发布，保留数据库中的旧摘要绑定。
        version += "+sha256." + digest;
    }
    descriptor.release = {"dcp.acoustic", std::move(version), std::move(digest)};
    descriptor.displayName = "Bellhop 已准备断面";
    descriptor.operations = {
        {std::string(kOperation), PayloadEncoding::kJson, PayloadEncoding::kBinary, PluginOperationKind::kCompute,
         PluginOperationVisibility::kPublic}
    };
    descriptor.limits = {1, 63, 64 * 1024 * 1024, kMaxInputBytes, kMaxResultBytes};
    return descriptor;
}

plugin::LoadedPlugin CreatePlugin(PluginDefinition descriptor, Configuration configuration)
{
    if (configuration.solverThreads < 1 || configuration.solverThreads > 8) {
        throw std::invalid_argument("FastAcoustic 常驻池线程数必须为 1 至 8");
    }
    if (configuration.snapshotDirectory.empty()) {
        throw std::invalid_argument("snapshot_directory 必须为非空的实例独占目录");
    }
    auto executor = std::make_unique<Executor>(std::move(configuration));
    auto* ownedExecutor = executor.get();
    return plugin::LoadedPlugin{
        std::move(descriptor),
        std::move(executor),
        {},
        [ownedExecutor](std::chrono::steady_clock::time_point deadline) { return ownedExecutor->Drain(deadline); }
    };
}
}  // namespace dcp::fast_acoustic_plugin
