/**
 * @file NodeExecutionClient.h
 * @brief 控制到执行节点的 v14 任务发布客户端
 */

#ifndef DCP_PLATFORM_TASK_NODE_EXECUTION_CLIENT_H
#define DCP_PLATFORM_TASK_NODE_EXECUTION_CLIENT_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "node/NodeTypes.h"
#include "transport/TaskStream.h"

namespace brpc {
class Channel;
}

namespace dcp {

/** @brief 节点 v14 客户端配置。 */
struct NodeExecutionClientOptions
{
    /// 建立连接及单次请求的最长等待，单位毫秒。
    int connectTimeout = 3000;
    int timeout = 120000;
};

/** @brief 向固定执行节点 endpoint 发布任务并维护正文流。 */
class NodeExecutionClient
{
public:
    /** @brief current 复核目录中的准确节点代次；未提供时按固定节点缓存。
     * 回调在缓存锁内同步执行，不得反入本客户端；所属目录须覆盖所有调用的寿命。
     * 已退役目标仍允许本次调用临时持有 Channel，但不会重新写入长期缓存。
     */
    explicit NodeExecutionClient(
        NodeExecutionClientOptions options = {}, std::function<bool(const NodeSessionIdentity&)> current = {}
    );
    ~NodeExecutionClient();

    NodeExecutionClient(const NodeExecutionClient&) = delete;
    NodeExecutionClient& operator=(const NodeExecutionClient&) = delete;

    /** @brief 发布本地输入，完整结果直接写入调用方接收端口；完成可同步执行且只执行一次。
     * 回调异常在完成边界隔离，不重试通知；捕获持续到实际通信尾部结束。
     * @param execution 接管首次任务描述、正文和本地绝对期限；发起前扣除已消耗时间，超时不承诺算法已停止。
     * 发布确认不确定时只查询原任务；未知保留可能继续，不重新发布或发送输入。
     * 已完整接收的业务错误保留原执行事实，不用本跳 Drained 覆盖仍可能继续的子执行事实。
     */
    void ExecuteTaskAsync(
        const NodeDispatchTarget& target, BoundExecution execution, TaskStream& streams,
        TaskPayloadReceiverFactory receiveResult, TaskDone done
    );
    /** @brief 中转只建立下游握手，不拥有完整输入或结果；正文由 relay 传播背压。
     * @param contract 已由控制端冻结的合同，成功时保持身份和固定配置，安装并返回只收紧的本跳期限。
     * @return 已绑定合同或握手失败；调用方绑定返回合同后才能开放正文。
     * RPC 发起前的目录复核等异常返回 Internal/NotStarted；发起后的未知失败保留 MayContinue。
     */
    std::variant<TaskStreamContract, TaskReport> OpenStream(
        const NodeDispatchTarget& target, execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay,
        TaskStreamContract contract
    );
    /** @brief 按 endpoint 与实例身份移除缓存；在途调用继续持有 Channel，旧事件不影响新实例。 */
    bool RemoveChannel(const NodeDispatchTarget& target);

    /** @brief 当前缓存的 Channel 条目数，供收敛断言与容量指标使用 */
    std::size_t ChannelCount() const;

private:
    friend class NodeExecutionClientTestPeer;

    using ChannelKey = std::pair<std::string, std::string>;

    /** @brief 在锁外初始化；缓存查找与安装均复核目录代次，退役目标仅返回临时借用。 */
    std::shared_ptr<brpc::Channel> GetChannel(const NodeDispatchTarget& target);
    /** @brief 仅删除本次调用使用的条目，保留随后创建的通道 */
    struct Impl;
    static void RemoveChannel(
        const std::shared_ptr<Impl>& impl, const NodeDispatchTarget& target, const std::shared_ptr<brpc::Channel>& entry
    );
    /** @brief 查询同一任务的真实排空；不将未知、逻辑终态或 Returned 当作退出证明。 */
    static TaskReport ConfirmFailedPublication(
        const std::shared_ptr<brpc::Channel>& channel, const std::string& taskId, const std::string& nodeInstanceId,
        std::chrono::steady_clock::time_point deadline, TaskReport failure
    );

    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_TASK_NODE_EXECUTION_CLIENT_H
