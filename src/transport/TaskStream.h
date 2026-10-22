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
namespace dcp::task::v13 {
class TaskAssignment;
}
namespace google::protobuf {
class Message;
}

namespace dcp {
struct TaskStreamOptions
{
    std::shared_ptr<storage::FileStore> files;
    std::size_t maxSessions = 256;
    std::size_t maxTransfers = 4;
    /// 全部流发送队列共用的容量，单位字节。
    std::size_t maxOutgoingSize = 256 * 1024 * 1024;
    std::shared_ptr<memory::MemoryBudget> memoryBudget{};
};

/** @brief 发送输入并接管结果的来源责任；所有捕获由会话保持至真实关闭尾部。 */
struct TaskStreamSourceCallbacks
{
    TaskDone complete;
    /// 单次握手 RPC/非法应答的值分类；领取完成权后才调用，不重试，捕获保持到握手真实尾部。
    std::function<TaskOutcome(int, std::string)> handshakeFailure;
    /// 根结果可装配已有预留；为空时完整结果进入调用方的本地缓存。
    TaskPayloadReceiverFactory receiveResult;
    /// 领取完成权后应用一次的失败政策；锁外调用，异常保留原失败，不得制造成功正文。
    std::function<TaskReport(TaskReport)> classifyFailure;
    /// 完整接管合法正文或远端失败后通知原始元数据；本地合成失败不触发，与完成权独立。
    TaskReportDone resultReceived;
    /// 本端真实关闭通知；不证明算法退出。
    std::function<void()> closed;
};
/** @brief 接管完整输入、执行并回传结果的责任；execute 为必需回调。 */
struct TaskStreamExecutorCallbacks
{
    std::function<void(TaskRequest, TaskDone)> execute;
    /// 在文件预留及接收正文前检查并保留运行时准入；保活由端口捕获拥有。
    std::function<std::optional<execution_contract::ExecutionFailure>(std::size_t)> admitInput;
    /// 执行端收到调用方完整结果确认后通知一次；调用在锁外，异常不阻止关闭排空。
    std::function<void()> resultConfirmed;
    /// 编码终态帧前观察有限元数据，调用在锁外；后续通信失败不能证明原结果未被接管。
    /// 恢复确认须保留原结果元数据，不能从 ACK 缺失推导允许替换或重放。
    std::function<void(TaskReport)> resultReady;
    /// 本流真实 on_closed 尾部通知一次，释放通信准入；不能作为算法真实退出证据。
    std::function<void()> closed;
};
/** @brief 双向中转的交付责任；回调和捕获保持至两端及最后转发/通知尾部结束。 */
struct TaskRelayCallbacks
{
    TaskReportDone complete;
    std::function<TaskReport(TaskReport)> classifyFailure;
    /// 合法成功元数据到达，只表达业务返回。
    std::function<void()> returned;
    /// 上游完整接管的合法 ACK；本地合成失败不触发。
    TaskReportDone resultReceived;
};
struct TaskStreamSnapshot
{
    std::size_t sessions = 0;
    std::size_t senders = 0;
    std::size_t receivers = 0;
    std::size_t outgoingSize = 0;
    std::size_t callbackTails = 0;
};

class TaskStream final
{
public:
    class Session;
    explicit TaskStream(TaskStreamOptions options);
    ~TaskStream();
    TaskStream(const TaskStream&) = delete;
    TaskStream& operator=(const TaskStream&) = delete;

    /** @brief 从建流 RPC 的唯一输入头读取长度；缺失头不同于明确零长度。
     * 适配入口校验一次后缓存到 TaskStreamRequest，后续会话只消费该缓存。
     */
    static std::optional<std::size_t> ReadInputSize(
        const brpc::Controller& controller, std::size_t maxInputSize, std::string& error
    );
    /** @brief 创建客户端流并拥有输入；握手 RPC 成功后调用 Session::StartInput。
     * complete 只在完整校验和本地提交后交付成功，允许同步失败且只交付一次。
     */
    std::shared_ptr<Session> Create(
        brpc::Controller& controller, TaskStreamContract contract, payload::Payload input,
        TaskStreamSourceCallbacks callbacks
    );
    /** @brief 拥有单次握手 RPC 的 Channel、Controller、消息及回调尾部；握手后才推送正文。 */
    std::shared_ptr<Session> Invoke(
        std::shared_ptr<brpc::Channel> channel, const google::protobuf::MethodDescriptor& method,
        BoundExecution execution, TaskStreamContract contract, TaskStreamSourceCallbacks callbacks
    );
    /** @brief 拥有未绑定子任务的业务值，只在发送时编码；输入头由正文建立，选择后才允许正文。
     * requesterInstanceId 来自客户端固定身份；父来源及绝对期限沿用已经准备的调用，不作同进程编码回读。
     */
    std::shared_ptr<Session> Invoke(
        std::shared_ptr<brpc::Channel> channel, const std::string& requesterInstanceId, TaskStreamChildRequest child,
        payload::Payload input, TaskStreamSourceCallbacks callbacks
    );
    /** @brief 接受当前 RPC 的流；只有完整输入才调用 execute。返回后 RPC 必须完成握手。
     * 不保存 Controller/response 指针；execute 的捕获须覆盖实际业务尾部。
     * 返回空会话时，rejection 保留接收准入的原始失败，调用方通过握手错误回复。
     */
    std::shared_ptr<Session> Accept(
        brpc::Controller& controller, TaskStreamContract contract, TaskStreamExecutorCallbacks callbacks,
        TaskReport* rejection = nullptr
    );
    /** @brief 拒绝握手时保留有界流身份，供对端先读取错误回复；不接纳正文或执行。 */
    bool AcceptRejected(brpc::Controller& controller, std::chrono::steady_clock::time_point deadline);
    void Close();
    /** @brief 等待流回调和发送尾部；禁止在本对象的完成或接收回调内等待。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    TaskStreamSnapshot Snapshot() const;

private:
    using RoleCallbacks = std::variant<TaskStreamSourceCallbacks, TaskStreamExecutorCallbacks>;
    struct Handshake;
    std::shared_ptr<Session> InvokeOwned(
        std::shared_ptr<Handshake> handshake, payload::Payload input, TaskStreamSourceCallbacks callbacks
    );
    enum class StreamAttachment
    {
        kCreate,
        kAccept
    };
    std::shared_ptr<Session> CreateClient(
        brpc::Controller& controller, std::variant<TaskStreamChildRequest, TaskStreamContract> contract,
        payload::Payload input, std::shared_ptr<const RoleCallbacks> callbacks,
        StreamAttachment attachment = StreamAttachment::kCreate
    );
    std::shared_ptr<Session> CreateExecutor(
        brpc::Controller& controller, TaskStreamContract contract, TaskStreamExecutorCallbacks callbacks,
        StreamAttachment attachment, TaskReport* rejection
    );
    struct State;
    std::shared_ptr<State> m_state;
};

class TaskStream::Session final
{
public:
    /** @brief 握手期安装完整合同，核对关联、输入头缓存和固定结果上限且不扩大期限。
     * 已绑定合同只允许精确匹配；正文开放后拒绝修改。
     */
    bool BindContract(TaskStreamContract contract);
    /** @brief 握手建立后开始推送输入，不等待算法；重复调用不重复发送。 */
    void StartInput();
    /** @brief 握手失败只结束本次通信，不重试或重执行。 */
    void FailHandshake(std::string message);
    /** @brief 明确握手拒绝，保留其失败码与未启动证明。 */
    void RejectHandshake(TaskOutcome failure);
    void Cancel();
    /** @brief 返回不延长会话寿命的取消端口。 */
    std::function<void()> Cancellation() const;
    ~Session();

private:
    friend class TaskStream;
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
        std::variant<TaskStreamChildRequest, TaskStreamContract> contract;
        TaskRelayCallbacks callbacks;
        std::function<std::variant<TaskStreamContract, TaskReport>(Session&)> open;
    };
    explicit TaskRelay(TaskRelayOptions options = {});
    ~TaskRelay();
    TaskRelay(const TaskRelay&) = delete;
    TaskRelay& operator=(const TaskRelay&) = delete;
    /** @brief 接受上游流；调用方随后绑定下游握手，只有两端握手成功才能回复上游。
     * report 只在调用方确认完整交付后报告成功，捕获保持到两个流的真实尾部结束。
     */
    std::shared_ptr<Session> Accept(
        brpc::Controller& upstream, TaskStreamContract contract, TaskRelayCallbacks callbacks
    );
    /** @brief 子调用中转先核对输入及来源，输出选择必须在 ConfirmHandshake 前完成。 */
    std::shared_ptr<Session> AcceptChild(
        brpc::Controller& upstream, TaskStreamChildRequest child, TaskRelayCallbacks callbacks
    );
    /** @brief 拒绝也接受并保留上游流身份，直到调用方读取回复后关闭；不接收或转发正文。 */
    bool AcceptRejected(brpc::Controller& upstream, std::chrono::steady_clock::time_point deadline);
    void Close();
    bool WaitDrained(std::chrono::milliseconds timeout);
    TaskStreamSnapshot Snapshot() const;

private:
    std::shared_ptr<Session> AcceptCall(
        brpc::Controller& upstream, std::variant<TaskStreamChildRequest, TaskStreamContract> contract,
        TaskRelayCallbacks callbacks
    );
    struct State;
    std::shared_ptr<State> m_state;
};

class TaskRelay::Session final
{
public:
    /** @brief 将下游流绑定到单次握手 Controller；不发送正文，重复绑定失败。 */
    bool Bind(brpc::Controller& downstream);
    /** @brief 握手期间追加交付观察者；各通知单独隔离异常，捕获保持到两端真实关闭。
     * 正文开放后拒绝追加，交付一次完成权仍由本会话维护。
     */
    bool ObserveDelivery(TaskReportDone observer);
    /** @brief 只观察上游完整接管的合法 ACK；合成通信失败不触发，捕获覆盖真实尾部。 */
    bool ObserveResultReceived(TaskReportDone observer);
    /** @brief 选定本机任务后，在正文开放前冻结一次失败政策；已有政策或开放正文后拒绝替换。 */
    bool SetFailurePolicy(std::function<TaskReport(TaskReport)> policy);
    /** @brief 握手阶段一次冻结控制端确认的输出合同及实例；既有选择只能精确匹配。 */
    bool BindContract(TaskStreamContract contract);
    /** @brief 下游握手应答只收紧本跳期限；身份、编码和容量必须与已冻结合同一致。
     * 调用方已按本跳发起时刻换算远端剩余值；仅在正文开放前接受，普通 BindContract 仍要求精确重绑。
     */
    bool BindHandshakeContract(TaskStreamContract contract);
    /** @brief 两端握手建立后开放正文转发；握手失败由适配器先写拒绝回复再关闭。 */
    bool ConfirmHandshake();
    /** @brief 领取一次握手拒绝完成权后，在锁外应用失败政策并交付同一报告。
     * 返回规范化失败供适配器编码；已有终结者时不再分类或通知，返回空。
     * 无法保留回复副本时也返回空，但已领取的通知与关闭仍执行；空结果的适配器仍须回复合法原失败。
     * 保留上游拒绝回复尾部至实际关闭或原期限，不开放正文；政策异常保留原失败。
     */
    std::optional<TaskReport> RejectHandshake(TaskReport failure);
    void Cancel();
    /** @brief 返回不延长会话寿命的取消端口，允许 RPC 返回后安全请求停止。 */
    std::function<void()> Cancellation() const;

private:
    friend class TaskRelay;
    struct Impl;
    explicit Session(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp

#endif
