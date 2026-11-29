/** @brief TaskStream 与 TaskRelay 共用的内部帧编解码、合同快照与期限工具；非公开接口。 */
#ifndef DCP_TRANSPORT_TASK_STREAM_INTERNAL_H
#define DCP_TRANSPORT_TASK_STREAM_INTERNAL_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include <brpc/controller.h>
#include <butil/iobuf.h>
#include <butil/strings/string_util.h>
#include <butil/time.h>

#include "ExecutionCodec.h"
#include "TaskStream.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "task_execution.pb.h"

namespace dcp::task_stream_detail {
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using execution_contract::ExecutionFailure;
using Frame = dcp::task::TaskStreamFrame;

inline constexpr unsigned char kDataTag = 0;
inline constexpr unsigned char kControlTag = 1;
inline constexpr std::size_t kMaxControlBytes = 128 * 1024;
inline constexpr std::int64_t kDeadlinePollMs = 20;
// 只保留失败/确认的通信尾部，不延长执行期限；重复取消不能重建尾部。
inline constexpr auto kFailureDrainGrace = std::chrono::milliseconds(50);

inline void AppendFrame(const Frame& frame, butil::IOBuf& packet)
{
    if (frame.ByteSizeLong() > kMaxControlBytes) {
        throw std::invalid_argument("流控制帧超过元数据上限");
    }
    butil::IOBufAsZeroCopyOutputStream output(&packet);
    if (!frame.SerializeToZeroCopyStream(&output)) {
        throw std::runtime_error("流控制帧序列化失败");
    }
}

inline butil::IOBuf ControlPacket(const Frame& frame)
{
    butil::IOBuf packet;
    packet.append(&kControlTag, 1);
    AppendFrame(frame, packet);
    return packet;
}

inline bool ReadControlFrame(const butil::IOBuf& packet, Frame& frame)
{
    // IOBuf 副本共享底层块，只移除本地视图中的类型字节，不改动待转发的原帧。
    auto body = packet;
    body.pop_front(1);
    butil::IOBufAsZeroCopyInputStream input(body);
    return frame.ParseFromZeroCopyStream(&input);
}

inline void WriteInputHeader(brpc::Controller& controller, std::size_t size)
{
    Frame header;
    header.mutable_input()->set_length(size);
    controller.request_attachment().clear();
    AppendFrame(header, controller.request_attachment());
}

inline void Deliver(const TaskDone& done, TaskOutcome outcome) noexcept
{
    if (!done) {
        return;
    }
    try {
        done(std::move(outcome));
    } catch (...) {
        ERRLOG("流式任务完成通知异常，完成权不再交付");
    }
}

inline void Deliver(const TaskReportDone& done, TaskReport report) noexcept
{
    if (!done) {
        return;
    }
    try {
        done(std::move(report));
    } catch (...) {
        ERRLOG("流中转交付观察通知异常，仍通知其他观察者");
    }
}

inline bool IsResultAcknowledgement(const butil::IOBuf& packet)
{
    if (packet.empty() || packet.size() > kMaxControlBytes + 1) {
        return false;
    }
    unsigned char tag;
    packet.copy_to(&tag, 1);
    if (tag != kControlTag) {
        return false;
    }
    Frame confirmation;
    return ReadControlFrame(packet, confirmation) && confirmation.has_result_received() &&
           confirmation.result_received();
}

inline void ValidateRequest(const TaskStreamRequest& request, Clock::time_point now)
{
    if (request.requestId.empty() || request.requestId.size() > 128 || request.maxInputSize == 0) {
        throw std::invalid_argument("流式调用的关联或输入接收上限无效");
    }
    if (request.deadline > now + std::chrono::milliseconds(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("流式调用期限超过通信支持范围");
    }
}

inline void ValidateContract(const TaskStreamContract& contract, Clock::time_point now)
{
    ValidateRequest(contract.request, now);
    if (contract.request.maxResultSize == 0 || !contract.request.inputSize ||
        ValidatePluginRelease(contract.selection.release) || ValidatePayloadEncoding(contract.inputEncoding) ||
        ValidatePayloadEncoding(contract.outputEncoding) || !IsValidUuid(contract.pluginInstanceId)) {
        throw std::invalid_argument("流式调用的绑定发布、编码或插件实例无效");
    }
}

inline void ValidateChildRequest(const TaskStreamChildRequest& child, Clock::time_point now)
{
    ValidateRequest(child.request, now);
    if (!child.request.inputSize) {
        throw std::invalid_argument("子调用缺少完整输入长度");
    }
}

/** @brief 发布完整的握手合同快照；variant 替换是同一事务，发送/回调读取不借用正在替换的分支。 */
class StreamContract
{
public:
    using Value = std::variant<TaskStreamChildRequest, TaskStreamContract>;
    explicit StreamContract(Value value)
        : m_value(std::make_shared<const Value>(std::move(value)))
    {
    }
    StreamContract(const StreamContract& other)
        : m_value(other.Snapshot())
    {
    }
    TaskStreamRequest Request() const
    {
        return std::visit([](const auto& value) { return value.request; }, *Snapshot());
    }
    PluginSelection Selection() const
    {
        const auto value = Snapshot();
        if (const auto* bound = std::get_if<TaskStreamContract>(value.get())) {
            return bound->selection;
        }
        // 未绑定时只可能编码/读取失败，失败分支不使用精确选择。
        return {};
    }
    PayloadEncoding InputEncoding() const
    {
        const auto value = Snapshot();
        if (const auto* bound = std::get_if<TaskStreamContract>(value.get())) {
            return bound->inputEncoding;
        }
        return PayloadEncoding::kUnspecified;
    }
    PayloadEncoding OutputEncoding() const
    {
        const auto value = Snapshot();
        const auto* bound = std::get_if<TaskStreamContract>(value.get());
        return bound ? bound->outputEncoding : PayloadEncoding::kUnspecified;
    }
    std::string PluginInstanceId() const
    {
        const auto value = Snapshot();
        const auto* bound = std::get_if<TaskStreamContract>(value.get());
        return bound ? bound->pluginInstanceId : std::string{};
    }
    /** @brief 输出前校验本会话冻结的发布、编码和准确实例；失败无需伪造成功上下文。 */
    void ValidateReport(const TaskReport& report) const
    {
        const auto* delivered = std::get_if<TaskDelivered>(&report.value);
        if (!delivered) {
            return;
        }
        const auto value = Snapshot();
        const auto* bound = std::get_if<TaskStreamContract>(value.get());
        if (!bound || delivered->encoding != bound->outputEncoding ||
            delivered->receipt.target != bound->selection.release ||
            delivered->receipt.operation != bound->selection.operation ||
            (!bound->pluginInstanceId.empty() && delivered->receipt.pluginInstanceId != bound->pluginInstanceId)) {
            throw std::invalid_argument("结果回执与本流冻结的发布、输出或准确实例不匹配");
        }
    }
    bool IsBound() const { return std::holds_alternative<TaskStreamContract>(*Snapshot()); }
    TaskStreamContract Bound() const { return std::get<TaskStreamContract>(*Snapshot()); }
    Value Copy() const { return *Snapshot(); }
    void Validate(Clock::time_point now) const
    {
        const auto value = Snapshot();
        if (const auto* bound = std::get_if<TaskStreamContract>(value.get())) {
            ValidateContract(*bound, now);
        } else {
            ValidateChildRequest(std::get<TaskStreamChildRequest>(*value), now);
        }
    }
    /** @brief 调用方持有会话阶段锁；既有绑定只接受完全相同的合同。 */
    bool Bind(TaskStreamContract bound, Clock::time_point now)
    {
        if (!CanBind(bound, now)) {
            return false;
        }
        m_value.store(std::make_shared<const Value>(std::move(bound)));
        return true;
    }
    /** @brief 中转适配器已完成本跳期限换算；仅期限可收紧，其余沿用既有绑定约束。 */
    bool BindHandshake(TaskStreamContract bound, Clock::time_point now)
    {
        const auto deadline = bound.request.deadline;
        const auto originalDeadline = Request().deadline;
        if (deadline > originalDeadline || deadline <= now) {
            return false;
        }
        bound.request.deadline = originalDeadline;
        if (!CanBind(bound, now)) {
            return false;
        }
        bound.request.deadline = deadline;
        m_value.store(std::make_shared<const Value>(std::move(bound)));
        return true;
    }

private:
    bool CanBind(const TaskStreamContract& bound, Clock::time_point now) const
    {
        const auto value = Snapshot();
        if (const auto* current = std::get_if<TaskStreamContract>(value.get())) {
            return *current == bound;
        }
        try {
            ValidateContract(bound, now);
        } catch (const std::invalid_argument&) {
            return false;
        }
        const auto& child = std::get<TaskStreamChildRequest>(*value);
        return bound.request.requestId == child.request.requestId &&
               bound.request.inputSize == child.request.inputSize && bound.request.deadline > now &&
               bound.request.deadline <= child.request.deadline &&
               child.operation.pluginId == bound.selection.release.pluginId &&
               child.operation.operation == bound.selection.operation;
    }
    std::shared_ptr<const Value> Snapshot() const { return m_value.load(); }
    std::atomic<std::shared_ptr<const Value>> m_value;
};

inline TaskReport Metadata(const TaskOutcome& outcome)
{
    std::string message;
    if (outcome.message.size() > protocol::kMaxMessageBytes) {
        butil::TruncateUTF8ToByteSize(outcome.message, protocol::kMaxMessageBytes, &message);
    } else {
        message = outcome.message;
    }
    if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
        return {
            TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt}, std::move(message)
        };
    }
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    return {
        ExecutionFailure::Create(
            failure.code, failure.fact, failure.diagnostics.substr(0, protocol::kMaxDiagnosticBytes),
            failure.externalCode
        ),
        std::move(message)
    };
}

inline timespec WallDeadline(Clock::time_point deadline)
{
    const auto remaining = std::max(deadline - Clock::now(), Clock::duration::zero());
    return butil::nanoseconds_from_now(std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count());
}
}  // namespace dcp::task_stream_detail

#endif  // DCP_TRANSPORT_TASK_STREAM_INTERNAL_H
