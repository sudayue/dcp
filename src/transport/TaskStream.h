/** @brief 同一次调用内的有界输入推送和结果回传；握手与业务完成分离。 */
#ifndef DCP_TRANSPORT_TASK_STREAM_H
#define DCP_TRANSPORT_TASK_STREAM_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "TaskExecution.h"

namespace brpc {
class Controller;
class Channel;
}  // namespace brpc
namespace google::protobuf {
class MethodDescriptor;
}
namespace dcp::task_stream::v9 {
class TaskStreamOpenRequest;
}

namespace dcp {
struct TaskStreamOptions
{
    std::shared_ptr<storage::FileStore> files;
    std::size_t maxSessions = 256;
    std::size_t maxTransfers = 4;
    std::size_t maxOutgoingBytes = 256 * 1024 * 1024;
};

/** @brief RPC 适配层冻结的输入、预算和期限，不从流正文选择任务。
 * 子调用握手前尚无输出选择；仅 Invoke 的 child 请求和 AcceptChild 允许输出合同暂缺，
 * 明确选择后才开放正文。已绑定执行入口仍要求完整输出合同。
 */
struct TaskStreamContext
{
    std::string requestId;
    PluginSelection selection;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
    std::string pluginInstanceId;
    std::optional<std::size_t> inputBytes;
    std::size_t maxInputBytes = 64 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    std::chrono::steady_clock::time_point deadline;
    /// 在文件预留及接收正文前检查并保留运行时准入；保活由端口捕获拥有。
    std::function<std::optional<execution_contract::ExecutionFailure>(std::size_t)> admitInput;
    /// 根结果可装配已有预留；为空时完整结果进入调用方的本地缓存。
    TaskPayloadReceiverFactory receiveResult;
    /// RPC 适配器的既有错误政策；为空时握手 RPC 失败按传输不确定性处理。
    std::function<TaskOutcome(int, std::string)> handshakeFailure;
    /// 中转适配器按准确实例处理下游失败；调用在锁外，不能产生成功正文。
    std::function<TaskReport(TaskReport)> classifyFailure;
    /// 合法成功元数据到达时观察业务返回；不宣告完整交付或真实退出，调用在锁外。
    std::function<void()> returned;
    /// 执行端收到调用方完整结果确认后通知一次；调用在锁外，异常不阻止关闭排空。
    std::function<void()> resultConfirmed;
    /// 执行端编码终态帧前观察有限元数据；完整 ACK 前的传输失败可替代待发结果，调用在锁外。
    std::function<void(TaskReport)> resultReady;
    /// 调用方完整接管合法正文或远端失败后通知；本地合成通信失败不触发，调用在锁外。
    std::function<void(TaskReport)> resultReceived;
    /// 本流真实 on_closed 尾部通知一次，释放通信准入；不能作为算法真实退出证据。
    std::function<void()> closed;
};
struct TaskStreamSnapshot
{
    std::size_t sessions = 0;
    std::size_t senders = 0;
    std::size_t receivers = 0;
    std::size_t outgoingBytes = 0;
    std::size_t callbackTails = 0;
};

class TaskStream final
{
public:
    class Session;
    using Execute = std::function<void(TaskRequest, TaskDone)>;
    explicit TaskStream(TaskStreamOptions options);
    ~TaskStream();
    TaskStream(const TaskStream&) = delete;
    TaskStream& operator=(const TaskStream&) = delete;

    /** @brief 创建客户端流并拥有输入；握手 RPC 成功后调用 Session::StartInput。
     * done 只在完整校验和本地提交后交付成功，允许同步失败且只交付一次。
     */
    std::shared_ptr<Session> Create(
        brpc::Controller& controller, TaskStreamContext context, payload::Payload input, TaskDone done
    );
    /** @brief 接纳订阅方创建的流并拥有待发输入；RPC 握手完成后调用 Session::StartInput。
     * 与 Create 共用完整结果校验和一次完成权，不保存 Controller 指针。
     */
    std::shared_ptr<Session> AcceptSource(
        brpc::Controller& controller, TaskStreamContext context, payload::Payload input, TaskDone done
    );
    /** @brief 拥有单次握手 RPC 的 Channel、Controller、消息及回调尾部；握手后才推送正文。 */
    std::shared_ptr<Session> Invoke(
        std::shared_ptr<brpc::Channel> channel, const google::protobuf::MethodDescriptor& method,
        task_stream::v9::TaskStreamOpenRequest request, TaskStreamContext context, payload::Payload input, TaskDone done
    );
    /** @brief 接受当前 RPC 的流；只有完整输入才调用 execute。返回后 RPC 必须完成握手。
     * 不保存 Controller/response 指针；execute 的捕获须覆盖实际业务尾部。
     */
    std::shared_ptr<Session> Accept(brpc::Controller& controller, TaskStreamContext context, Execute execute);
    /** @brief 为订阅领取创建接收流；只有完整校验后的输入才交付 execute。
     * 调用方自行发起并拥有领取 RPC 的 Controller 和消息尾部；握手失败须调用 FailHandshake。
     */
    std::shared_ptr<Session> CreateReceiver(brpc::Controller& controller, TaskStreamContext context, Execute execute);
    void Close();
    /** @brief 等待流回调和发送尾部；禁止在本对象的完成或接收回调内等待。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    TaskStreamSnapshot Snapshot() const;

private:
    enum class StreamAttachment
    {
        kCreate,
        kAccept
    };
    enum class OutputSelection
    {
        kBound,
        kAwaitChildSelection
    };
    std::shared_ptr<Session> CreateClient(
        brpc::Controller& controller, TaskStreamContext context, payload::Payload input, TaskDone done,
        OutputSelection outputSelection, StreamAttachment attachment = StreamAttachment::kCreate
    );
    std::shared_ptr<Session> CreateExecutor(
        brpc::Controller& controller, TaskStreamContext context, Execute execute, StreamAttachment attachment
    );
    struct State;
    std::shared_ptr<State> m_state;
};

class TaskStream::Session final
{
public:
    /** @brief 握手建立后开始推送输入，不等待算法；重复调用不重复发送。 */
    void StartInput();
    /** @brief 握手失败只结束本次通信，不重试或重执行。 */
    void FailHandshake(std::string message);
    /** @brief 明确握手拒绝，保留其失败码与未启动证明。 */
    void RejectHandshake(TaskOutcome failure);
    void Cancel();
    ~Session();

private:
    friend class TaskStream;
    bool SelectOperation(
        PayloadEncoding inputEncoding, PayloadEncoding outputEncoding, std::string pluginInstanceId,
        PluginRelease release = {}
    );
    struct Impl;
    explicit Session(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};

struct TaskRelayOptions
{
    std::size_t maxSessions = 256;
};

/** @brief 中间节点的双向流中转；逐块传播背压，不接收为完整 Payload 或创建缓存文件。 */
class TaskRelay final
{
public:
    class Session;
    /** @brief 一次已经准备的转发及其完成责任；捕获覆盖真实通信尾部，不拥有完整载荷。 */
    struct Dispatch
    {
        std::function<std::optional<TaskReport>(Session&, TaskStreamContext&)> open;
        TaskReportDone complete;
        std::function<TaskReport(TaskReport)> classifyFailure;
        std::function<void()> returned;
    };
    explicit TaskRelay(TaskRelayOptions options = {});
    ~TaskRelay();
    TaskRelay(const TaskRelay&) = delete;
    TaskRelay& operator=(const TaskRelay&) = delete;
    /** @brief 接受上游流；调用方随后绑定下游握手，只有两端握手成功才能回复上游。
     * report 只在调用方确认完整交付后报告成功，捕获保持到两个流的真实尾部结束。
     */
    std::shared_ptr<Session> Accept(brpc::Controller& upstream, TaskStreamContext context, TaskReportDone report);
    /** @brief 子调用中转先核对输入及来源，输出选择必须在 ConfirmHandshake 前完成。 */
    std::shared_ptr<Session> AcceptChild(brpc::Controller& upstream, TaskStreamContext context, TaskReportDone report);
    /** @brief 拒绝也接受并保留上游流身份，直到调用方读取回复后关闭；不接收或转发正文。 */
    bool AcceptRejected(brpc::Controller& upstream, std::chrono::steady_clock::time_point deadline);
    void Close();
    bool WaitDrained(std::chrono::milliseconds timeout);
    TaskStreamSnapshot Snapshot() const;

private:
    std::shared_ptr<Session> AcceptCall(
        brpc::Controller& upstream, TaskStreamContext context, TaskReportDone report, bool awaitingSelection
    );
    struct State;
    std::shared_ptr<State> m_state;
};

class TaskRelay::Session final
{
public:
    /** @brief 将下游流绑定到单次握手 Controller；不发送正文，重复绑定失败。 */
    bool Bind(brpc::Controller& downstream);
    /** @brief 接纳订阅方创建的下游流；只有 ConfirmHandshake 后才转发正文，重复绑定失败。 */
    bool AcceptConsumer(brpc::Controller& downstream);
    /** @brief 握手期间追加交付观察者；各通知单独隔离异常，捕获保持到两端真实关闭。
     * 正文开放后拒绝追加，交付一次完成权仍由本会话维护。
     */
    bool ObserveDelivery(TaskReportDone observer);
    /** @brief 只观察上游完整接管的合法 ACK；合成通信失败不触发，捕获覆盖真实尾部。 */
    bool ObserveResultReceived(TaskReportDone observer);
    /** @brief 选定本机任务后，在正文开放前冻结一次失败政策；已有政策或开放正文后拒绝替换。 */
    bool SetFailurePolicy(std::function<TaskReport(TaskReport)> policy);
    /** @brief 握手阶段一次冻结控制端确认的输出合同及实例；既有选择只能精确匹配。 */
    bool SelectOperation(
        PayloadEncoding inputEncoding, PayloadEncoding outputEncoding, std::string pluginInstanceId,
        PluginRelease release = {}
    );
    /** @brief 两端握手建立后开放正文转发；握手失败由适配器先写拒绝回复再关闭。 */
    bool ConfirmHandshake();
    void RejectHandshake(TaskReport failure);
    /** @brief 下游握手拒绝时保留其错误事实；没有执行重试。 */
    void Reject(TaskReport failure);
    void Cancel();

private:
    friend class TaskRelay;
    struct Impl;
    explicit Session(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp

#endif
