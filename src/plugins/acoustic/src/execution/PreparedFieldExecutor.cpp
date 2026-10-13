#include "PreparedFieldExecutor.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include <nlohmann/json.hpp>

#include "FastAcoustic.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "infra/log/Log.h"
#include "prepared_field/FieldWireFormat.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;

namespace {
/** @brief SAX 不建立 DOM；按容器扩容、map 节点和字符串副本保守预留，再进行唯一 DOM 解析。 */
class JsonMemoryPreflight final : public nlohmann::json_sax<nlohmann::json>
{
public:
    JsonMemoryPreflight(std::size_t maximum, const PluginExecutionContext& context)
        : m_maximum(maximum)
        , m_context(context)
    {
        Reserve(256);
    }

    std::size_t ReservedBytes() const noexcept { return m_reserved; }

    bool null() override { return AddNode(); }
    bool boolean(bool) override { return AddNode(); }
    bool number_integer(number_integer_t) override { return AddNode(); }
    bool number_unsigned(number_unsigned_t) override { return AddNode(); }
    bool number_float(number_float_t, const string_t&) override { return AddNode(); }
    bool string(string_t& value) override { return AddString(value); }
    bool binary(binary_t&) override { throw std::invalid_argument("物理 JSON 不支持 binary 节点"); }
    bool start_object(std::size_t) override { return StartContainer(); }
    bool key(string_t& value) override { return AddString(value); }
    bool end_object() override
    {
        --m_depth;
        return true;
    }
    bool start_array(std::size_t) override { return StartContainer(); }
    bool end_array() override
    {
        --m_depth;
        return true;
    }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override
    {
        throw std::invalid_argument("物理 JSON 语法错误");
    }

private:
    void Reserve(std::size_t bytes)
    {
        if ((++m_events % 1024) == 0) {
            if (std::chrono::steady_clock::now() >= m_context.deadline) {
                throw FastAcousticDeadlineExceeded();
            }
            if (m_context.stopRequested && m_context.stopRequested()) {
                throw FastAcousticCancelled();
            }
        }
        if (bytes > m_maximum - m_reserved) {
            throw std::length_error("物理 JSON 的 DOM 预留超过单请求工作额度");
        }
        m_reserved += bytes;
    }
    bool AddNode()
    {
        // 128 字节覆盖 JSON 值、map 节点和数组几何扩容，同时保留 parser 栈余量。
        Reserve(128);
        return true;
    }
    bool AddString(const string_t& value)
    {
        AddNode();
        if (value.size() > (m_maximum - m_reserved) / 2) {
            throw std::length_error("物理 JSON 字符串预留超过单请求工作额度");
        }
        Reserve(value.size() * 2);
        return true;
    }
    bool StartContainer()
    {
        if (++m_depth > 64) {
            throw std::invalid_argument("物理 JSON 嵌套层数超过 64");
        }
        return AddNode();
    }

    std::size_t m_maximum;
    const PluginExecutionContext& m_context;
    std::size_t m_events = 0;
    std::size_t m_reserved = 0;
    std::size_t m_depth = 0;
};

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

std::size_t AxisCount(const nlohmann::json& input, const char* axis, const char* count)
{
    if (!input.contains(axis)) {
        throw std::invalid_argument(std::string("物理 JSON 缺少 ") + axis);
    }
    const auto& values = input.at(axis);
    if (values.is_array()) {
        if (values.empty()) {
            throw std::invalid_argument(std::string(axis) + " 不能为空");
        }
        return values.size();
    }
    if (!values.is_object() || !values.contains(count) || !values.at(count).is_number_integer()) {
        throw std::invalid_argument(std::string(axis) + " 必须为数组或含整数 " + count + " 的对象");
    }
    const auto number = values.at(count).get<std::int64_t>();
    if (number <= 0 || static_cast<std::uint64_t>(number) > prepared_field::kMaxFieldCells) {
        throw std::invalid_argument(std::string(axis) + " 网格数量必须在 1 至 4000000 范围内");
    }
    return static_cast<std::size_t>(number);
}

std::size_t CheckPublicInput(const nlohmann::json& input, std::size_t maxResultBytes)
{
    if (!input.is_object()) {
        throw std::invalid_argument("已准备断面物理 JSON 根节点必须为对象");
    }
    const auto runType = input.value("RunType", std::string("Coherent"));
    if (runType != "Coherent" && runType != "Incoherent" && runType != "SemiCoherent") {
        throw std::invalid_argument("已准备断面仅支持 Coherent、Incoherent、SemiCoherent TL");
    }
    if (input.contains("NumThreads")) {
        if (!input.at("NumThreads").is_number_integer() || input.at("NumThreads").get<std::int64_t>() <= 0) {
            throw std::invalid_argument("NumThreads 必须为正整数");
        }
    }
    const auto depthCount = AxisCount(input, "RecvDepth", "NRz");
    const auto rangeCount = AxisCount(input, "RecvRange", "NRr");
    if (depthCount > prepared_field::kMaxFieldCells / rangeCount) {
        throw std::length_error("TL 网格超过 4000000 个值");
    }
    const auto resultBytes = 32 + depthCount * rangeCount * sizeof(double);
    if (resultBytes > maxResultBytes) {
        throw std::length_error("请求 TL 网格超过结果额度");
    }
    return resultBytes;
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

PreparedFieldExecutor::PreparedFieldExecutor(AcousticConfiguration configuration)
    : m_configuration(std::move(configuration))
    , m_solver(m_configuration.solverThreads)
    , m_snapshots(m_configuration)
{
    if (m_configuration.maxWorkBytes == 0 || m_configuration.maxWorkBytes > 256 * 1024 * 1024) {
        throw std::invalid_argument("已准备断面单请求工作额度必须在 1 至 256 MiB 范围内");
    }
}

ExecutorOutcome PreparedFieldExecutor::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    Timings timings{request, context};
    // 宿主固定 max_running=1；独占锁同时防止直接消费者绕过该实例约束。
    std::unique_lock<std::mutex> executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock()) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本实例已有 Bellhop 断面在执行");
    }
    if (request.operation != acoustic_plugin::kSolvePreparedFieldOperation ||
        request.inputEncoding != PayloadEncoding::kJson) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "已准备断面操作或输入编码不匹配");
    }
    if (request.inputData.size() > acoustic_plugin::kMaxPreparedFieldInputBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "物理 JSON 正文超过 60 MiB");
    }
    if (StopRequested(context)) {
        return ExecutorOutcome::Failed(StopCode(context), "断面解析前已停止");
    }
    const auto receivedBytes = request.inputData.capacity() + 1;
    if (receivedBytes >= m_configuration.maxWorkBytes) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "收到正文 capacity 耗尽工作额度");
    }
    static_cast<void>(m_snapshots.TrySubmit(request.requestId, request.inputData));
    try {
        timings.Start(Timings::Stage::kParse);
        const auto remainingWorkBytes = m_configuration.maxWorkBytes - receivedBytes;
        JsonMemoryPreflight preflight(remainingWorkBytes, context);
        if (!nlohmann::json::sax_parse(request.inputData, &preflight)) {
            throw std::invalid_argument("物理 JSON 预检失败");
        }
        std::size_t parseEvents = 0;
        auto input = nlohmann::json::parse(request.inputData, [&](int, nlohmann::json::parse_event_t, nlohmann::json&) {
            if ((++parseEvents % 1024) == 0) {
                if (std::chrono::steady_clock::now() >= context.deadline) {
                    throw FastAcousticDeadlineExceeded();
                }
                if (context.stopRequested && context.stopRequested()) {
                    throw FastAcousticCancelled();
                }
            }
            return true;
        });
        const auto publicationMaximum = std::min(context.maxResultSize, prepared_field::kMaxFieldResultBytes);
        const auto requiredResultBytes = CheckPublicInput(input, publicationMaximum);
        const auto requestedThreads = input.value("NumThreads", std::int64_t(1));
        timings.requestedThreads = static_cast<std::uint32_t>(
            std::min<std::int64_t>(requestedThreads, std::numeric_limits<std::uint32_t>::max())
        );
        // 实例固定池容量和本次 Runtime 配额共同限制请求线程，不修改调试原文。
        input["NumThreads"] = std::min<std::size_t>(
            static_cast<std::size_t>(requestedThreads), std::min(context.allowedThreads, m_configuration.solverThreads)
        );
        if (input["NumThreads"].get<std::size_t>() == 0) {
            throw std::length_error("本次执行没有求解线程配额");
        }
        timings.Finish();
        if (StopRequested(context)) {
            return ExecutorOutcome::Failed(StopCode(context), "断面求解前已停止");
        }
        timings.Start(Timings::Stage::kSolve);
        auto result = m_solver.Solve(input, context, remainingWorkBytes);
        timings.Finish();
        timings.actualThreads = result.NumThreads;
        if (StopRequested(context)) {
            return ExecutorOutcome::Failed(StopCode(context), "断面编码前已停止");
        }
        // 原核已释放模型和临时工作，只保留 DOM、结果及编码；二进制结果预留由原核共同预算。
        timings.Start(Timings::Stage::kEncode);
        const auto resultCapacity = result.TLout.capacity() * sizeof(double);
        if (preflight.ReservedBytes() > remainingWorkBytes ||
            resultCapacity > remainingWorkBytes - preflight.ReservedBytes() ||
            requiredResultBytes + 1 > remainingWorkBytes - preflight.ReservedBytes() - resultCapacity) {
            throw std::length_error("原核结果及最终编码超过实际剩余工作额度");
        }
        if (result.NRz != AxisCount(input, "RecvDepth", "NRz") || result.NRr != AxisCount(input, "RecvRange", "NRr")) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "原核返回维度与请求不一致");
        }
        auto encoded = prepared_field::FieldWireFormat::Encode(result, publicationMaximum);
        if (const auto* failure = std::get_if<prepared_field::FieldWireFailure>(&encoded)) {
            return ExecutorOutcome::Failed(
                failure->code == prepared_field::FieldWireFailureCode::kCapacity ? ExecutionCode::kUnavailable
                                                                                 : ExecutionCode::kExecutionFailed,
                failure->message
            );
        }
        auto bytes = std::get<std::string>(std::move(encoded));
        if (bytes.capacity() + 1 > remainingWorkBytes - preflight.ReservedBytes() - resultCapacity) {
            throw std::length_error("最终编码 capacity 超过实际剩余工作额度");
        }
        if (bytes.size() != requiredResultBytes) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "原核返回网格与请求不一致");
        }
        timings.Finish();
        timings.resultBytes = bytes.size();
        return ExecutorOutcome::Succeeded(std::move(bytes));
    } catch (const FastAcousticDeadlineExceeded& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kTimeout, error.what());
    } catch (const FastAcousticCancelled& error) {
        return ExecutorOutcome::Failed(StopCode(context), error.what());
    } catch (const nlohmann::json::exception& error) {
        return ExecutorOutcome::Failed(
            ExecutionCode::kInvalidArgument, std::string("物理 JSON 字段无效：") + error.what()
        );
    } catch (const std::invalid_argument& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, error.what());
    } catch (const std::length_error& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, error.what());
    } catch (const std::bad_alloc&) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Bellhop 断面内存分配失败");
    } catch (const std::exception& error) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, error.what());
    }
}

bool PreparedFieldExecutor::Drain(std::chrono::steady_clock::time_point deadline)
{
    const auto poolDrained = m_solver.Drain(deadline);
    const auto snapshotsDrained = m_snapshots.Drain(deadline);
    return poolDrained && snapshotsDrained;
}
}  // namespace dcp::plugin
