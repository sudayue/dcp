#include "FastAcousticPlugin.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

#include <butil/sys_byteorder.h>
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
using plugin::InputSnapshotWriter;
using plugin::JsonInputError;
using plugin::PluginExecutionContext;

constexpr std::string_view kOperation = "calculate";
constexpr std::size_t kMaxInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kMaxResultBytes = 32 * 1024 * 1024;
constexpr std::size_t kMaxWorkBytes = 256 * 1024 * 1024;
constexpr std::size_t kMaxFieldCells = 4000000;
constexpr std::string_view kFieldMagic = "BTL1";
// BTL1 头只包含格式标识和两个维度；正文为深度主序的小端 binary64，不使用 C++ 对象布局序列化。
constexpr std::size_t kDepthCountOffset = kFieldMagic.size();
constexpr std::size_t kRangeCountOffset = kDepthCountOffset + sizeof(std::uint32_t);
constexpr std::size_t kFieldHeaderSize = kRangeCountOffset + sizeof(std::uint32_t);
constexpr std::size_t kScalarSize = sizeof(double);
// 编译时分别检查本机 double 的宽度和浮点表示，避免 sizeof 改变线上合同。
static_assert(sizeof(double) == sizeof(std::uint64_t), "BTL1：double 必须为 64 位");
static_assert(std::numeric_limits<double>::is_iec559, "BTL1：double 必须采用 IEEE754 浮点表示");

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

void WriteUint32LittleEndian(std::string& bytes, std::size_t offset, std::uint32_t value)
{
    const auto littleEndian = butil::ByteSwapToLE32(value);
    std::memcpy(bytes.data() + offset, &littleEndian, sizeof(littleEndian));
}

void WriteBinary64LittleEndian(std::string& bytes, std::size_t offset, double value)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, kScalarSize);
    const auto littleEndian = butil::ByteSwapToLE64(bits);
    std::memcpy(bytes.data() + offset, &littleEndian, sizeof(littleEndian));
}

ExecutorOutcome EncodeResult(const FastAcousticLocalResult& result, std::size_t maxBytes)
{
    if (result.NRz == 0 || result.NRr == 0 || result.NumThreads == 0) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "原核维度及实际线程数必须为正");
    }
    const auto cells = static_cast<std::uint64_t>(result.NRz) * result.NRr;
    if (cells > kMaxFieldCells) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "BTL1 网格超过单场单元数上限");
    }
    const auto totalBytes = kFieldHeaderSize + static_cast<std::size_t>(cells) * kScalarSize;
    if (totalBytes > std::min(maxBytes, kMaxResultBytes)) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "BTL1 完整正文超过结果字节额度");
    }
    if (result.TLout.size() != cells) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "BTL1 TLout 长度与网格维度不一致");
    }
    if (!std::all_of(result.TLout.begin(), result.TLout.end(), [](double value) { return std::isfinite(value); })) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "BTL1 TLout 含非有限数值");
    }
    std::string bytes(totalBytes, '\0');
    bytes.replace(0, kFieldMagic.size(), kFieldMagic);
    WriteUint32LittleEndian(bytes, kDepthCountOffset, result.NRz);
    WriteUint32LittleEndian(bytes, kRangeCountOffset, result.NRr);
    for (std::size_t index = 0; index < result.TLout.size(); ++index) {
        WriteBinary64LittleEndian(bytes, kFieldHeaderSize + index * kScalarSize, result.TLout[index]);
    }
    return ExecutorOutcome::Succeeded(std::move(bytes));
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

/** @brief 读取一种接收轴；数组与计数对象维持原入口各自的错误分类。 */
std::variant<std::size_t, ExecutorOutcome> ReadGridAxis(
    const nlohmann::json& input, const char* axis, const char* count
)
{
    if (!input.contains(axis)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, std::string("物理 JSON 缺少 ") + axis);
    }
    const auto& values = input.at(axis);
    if (values.is_array()) {
        if (values.empty()) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, std::string(axis) + " 不能为空");
        }
        return values.size();
    }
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
    return static_cast<std::size_t>(number);
}

/** @brief 公开入口已确认的接收网格及完整 BTL1 字节数；不代替原核物理校验。 */
struct ValidatedGrid
{
    std::size_t depthCount;
    std::size_t rangeCount;
    std::size_t resultBytes;
};

std::variant<ValidatedGrid, ExecutorOutcome> CheckPublicInput(const nlohmann::json& input, std::size_t maxResultBytes)
{
    if (!input.is_object()) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "已准备断面物理 JSON 根节点必须为对象");
    }
    if (input.contains("NumThreads")) {
        if (!input.at("NumThreads").is_number_integer() || input.at("NumThreads").get<std::int64_t>() <= 0) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "NumThreads 必须为正整数");
        }
    }
    auto depth = ReadGridAxis(input, "RecvDepth", "NRz");
    if (auto* failure = std::get_if<ExecutorOutcome>(&depth)) {
        return std::move(*failure);
    }
    auto range = ReadGridAxis(input, "RecvRange", "NRr");
    if (auto* failure = std::get_if<ExecutorOutcome>(&range)) {
        return std::move(*failure);
    }
    const auto depthCount = std::get<std::size_t>(depth);
    const auto rangeCount = std::get<std::size_t>(range);
    if (depthCount > kMaxFieldCells / rangeCount) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "TL 网格超过 4000000 个值");
    }
    const auto resultBytes = kFieldHeaderSize + depthCount * rangeCount * kScalarSize;
    if (resultBytes > maxResultBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "请求 TL 网格超过结果额度");
    }
    return ValidatedGrid{depthCount, rangeCount, resultBytes};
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
    std::size_t inputBytes = request.Input().size();
    std::size_t resultBytes = 0;
    std::uint32_t requestedThreads = 1;
    std::uint32_t actualThreads = 0;
    Stage activeStage = Stage::kNone;
    std::chrono::steady_clock::time_point stageStarted = started;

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
            ElapsedMs(started), inputBytes, resultBytes, requestedThreads, actualThreads
        );
    }
};

PluginContract MakeContract()
{
    return {
        {"dcp.acoustic", DCP_FAST_ACOUSTIC_PLUGIN_VERSION},
        {{std::string(kOperation), PayloadEncoding::kJson, PayloadEncoding::kBinary}}
    };
}

PluginPublishedLimits MakePublishedLimits()
{
    return {1, 63, 64 * 1024 * 1024, kMaxInputBytes, kMaxResultBytes};
}
}  // namespace

FastAcousticPlugin::FastAcousticPlugin(Configuration configuration, std::string displayName)
    : Plugin(MakeContract(), std::move(displayName), MakePublishedLimits())
    , m_configuration(std::move(configuration))
{
    if (m_configuration.solverThreads < 1 || m_configuration.solverThreads > 8) {
        throw std::invalid_argument("FastAcoustic 常驻池线程数必须为 1 至 8");
    }
}

FastAcousticPlugin::~FastAcousticPlugin() = default;

bool FastAcousticPlugin::InitializeResources(const plugin::PluginExecutionConfig& configuration, std::string& error)
{
    error.clear();
    if (m_threadPool || m_snapshots) {
        error = "FastAcoustic 本代资源已初始化或已开始初始化";
        return false;
    }
    if (m_configuration.snapshotDirectory.empty()) {
        error = "snapshot_directory 必须为非空的实例独占目录";
        return false;
    }
    m_threadPool = std::make_unique<ThreadPool>(m_configuration.solverThreads);
    auto snapshots = MakeSnapshotOptions(m_configuration);
    snapshots.memoryBudget = configuration.memoryBudget;
    m_snapshots = std::make_unique<InputSnapshotWriter>(snapshots);
    return true;
}

bool FastAcousticPlugin::DrainResourcesUntil(std::chrono::steady_clock::time_point deadline)
{
    const bool poolDrained = !m_threadPool || m_threadPool->CloseAndDrainUntil(deadline);
    const bool snapshotsDrained = !m_snapshots || m_snapshots->Drain(deadline);
    return poolDrained && snapshotsDrained;
}

ExecutorOutcome FastAcousticPlugin::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    Timings timings{request, context};
    if (!m_threadPool || !m_snapshots) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学插件资源尚未初始化");
    }
    // 宿主固定 max_running=1；独占锁同时防止直接消费者绕过该实例约束。
    std::unique_lock<std::mutex> executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock()) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本实例已有 Bellhop 断面在执行");
    }
    if (StopRequested(context)) {
        return ExecutorOutcome::Failed(StopCode(context), "断面解析前已停止");
    }
    const auto receivedBytes = request.Input().capacity() + 1;
    if (receivedBytes >= kMaxWorkBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "收到正文 capacity 耗尽工作额度");
    }
    static_cast<void>(m_snapshots->TrySubmit(request.requestId, request.Input(), PayloadEncoding::kJson));
    try {
        timings.Start(Timings::Stage::kParse);
        const auto remainingWorkBytes = kMaxWorkBytes - receivedBytes;
        auto parsed = ParseJsonInput(request.Input(), remainingWorkBytes, context);
        request.ReleaseInput();
        auto& input = parsed.value;
        const auto publicationMaximum = std::min(context.maxResultSize, kMaxResultBytes);
        auto checkedGrid = CheckPublicInput(input, publicationMaximum);
        if (auto* failure = std::get_if<ExecutorOutcome>(&checkedGrid)) {
            return std::move(*failure);
        }
        const auto grid = std::get<ValidatedGrid>(checkedGrid);
        const auto requestedThreads = input.value("NumThreads", std::int64_t(1));
        timings.requestedThreads = static_cast<std::uint32_t>(
            std::min<std::int64_t>(requestedThreads, std::numeric_limits<std::uint32_t>::max())
        );
        // 实例固定池容量和本次 Runtime 配额共同限制请求线程，不修改调试原文。
        const auto hostThreadLimit = std::min(context.allowedThreads, m_configuration.solverThreads);
        const auto effectiveThreads = std::min(static_cast<std::size_t>(requestedThreads), hostThreadLimit);
        input["NumThreads"] = effectiveThreads;
        if (effectiveThreads == 0) {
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
            grid.resultBytes + 1 > remainingWorkBytes - parsed.reservedBytes - resultCapacity) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "原核结果及最终编码超过实际剩余工作额度");
        }
        if (result.NRz != grid.depthCount || result.NRr != grid.rangeCount) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "原核返回维度与请求不一致");
        }
        const auto encodingCapacity = grid.resultBytes + 1;
        const auto encodingEnvelope = parsed.reservedBytes + resultCapacity + encodingCapacity;
        if (!context.ReduceWorkingMemoryTo(encodingEnvelope)) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "编码阶段剩余工作及结果超过执行预留");
        }
        auto encoded = EncodeResult(result, publicationMaximum);
        if (!encoded.IsSucceeded()) {
            return encoded;
        }
        auto bytes = std::move(encoded).TakeResultData();
        if (bytes.capacity() + 1 > encodingCapacity) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "最终编码 capacity 超过编码阶段预留");
        }
        if (bytes.size() != grid.resultBytes) {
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

}  // namespace dcp::fast_acoustic_plugin
