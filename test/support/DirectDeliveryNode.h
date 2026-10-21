/** @brief 测试的有限直接交付来源；使用正式TaskStream，保留可注入的确认及编码错误。 */
#ifndef DCP_TEST_SUPPORT_DIRECT_DELIVERY_NODE_H
#define DCP_TEST_SUPPORT_DIRECT_DELIVERY_NODE_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "ScopeExit.h"
#include "contracts/ExecutionCall.h"
#include "infra/identity/Uuid.h"
#include "plugin_registration_service.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"
#include "workflow.pb.h"

namespace dcp::test {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
class DirectDeliveryNode final : public task::v13::PluginTaskService,
                                 public node::v13::PluginRegistrationService,
                                 public execution::v13::ExecutionReportService,
                                 public workflow::v13::WorkflowService
{
    struct OutgoingTail;

public:
    explicit DirectDeliveryNode(std::shared_ptr<TaskStream> streams, std::string nodeId = GenerateUuidV4())
        : streams(std::move(streams))
    {
        instanceId = std::move(nodeId);
        if (server.AddService(static_cast<task::v13::PluginTaskService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            server.AddService(
                static_cast<node::v13::PluginRegistrationService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
            server.AddService(
                static_cast<execution::v13::ExecutionReportService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
            server.AddService(static_cast<workflow::v13::WorkflowService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
                0 ||
            server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("测试直接交付节点启动失败");
        }
    }
    ~DirectDeliveryNode() override
    {
        Close();
        RequireTestDrain(WaitDrained(3s), "DirectDeliveryNode 自身出站回调");
    }
    /** @brief 关闭自身来源并取消本节点出站，不关闭借用的共享 TaskStream。 */
    void Close()
    {
        std::lock_guard<std::mutex> closeLock(m_closeMutex);
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            changed.notify_all();
        }
        if (!m_serverStopped) {
            server.Stop(0);
            server.Join();
            m_serverStopped = true;
        }
        std::vector<std::weak_ptr<OutgoingTail>> outgoing;
        {
            std::lock_guard<std::mutex> lock(mutex);
            outgoing = m_outgoing;
        }
        for (const auto& weak : outgoing) {
            if (const auto tail = weak.lock()) {
                std::function<void()> cancel;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    cancel = tail->cancel;
                }
                // tail 的最后一次析构也会领取 mutex，必须在锁外释放临时拥有者。
                if (cancel) {
                    cancel();
                }
            }
        }
    }
    /** @brief 等待本节点所有回调捕获真实析构，业务完成或 closed 通知不能替代此尾部。 */
    bool WaitDrained(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, timeout, [this] { return m_outbound == 0; });
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(server.listen_address().port); }
    void SetPluginEndpoint(std::string endpoint)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            pluginEndpoint = std::move(endpoint);
        }
        DeliverPending();
    }
    void Publish(execution_contract::ExecutionAssignment value, std::string body)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            metadata = std::move(value);
            m_activityRecords[metadata.binding.taskId] = ActivityRecord{metadata.binding.pluginInstanceId};
            taskDeadline = Clock::now() + taskTimeout;
            bytes = std::move(body);
            published = true;
            received = false;
            deliveryCancelled = false;
            receivedReport.reset();
            confirmedReport.reset();
            reported = false;
            authorized = false;
            connected = false;
        }
        DeliverPending();
    }
    void RegisterPlugin(
        google::protobuf::RpcController*, const common::v13::PluginInstanceAdvertisement* request,
        common::v13::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        {
            std::lock_guard<std::mutex> lock(mutex);
            pluginEndpoints[request->instance_id()] = request->endpoint();
        }
        response->set_success(true);
        DeliverPending();
    }
    void PluginHeartbeat(
        google::protobuf::RpcController*, const common::v13::PluginHeartbeatRequest*,
        common::v13::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_registered(true);
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v13::ExecutionStateReport*,
        execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const workflow::v13::CancelChildRequest*,
        execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_accepted(true);
    }
    bool Wait(std::function<bool()> ready)
    {
        std::unique_lock<std::mutex> lock(mutex);
        const auto deadline = Clock::now() + 3s;
        while (!ready()) {
            if (Clock::now() >= deadline) {
                return false;
            }
            changed.wait_until(lock, std::min(deadline, Clock::now() + 10ms));
        }
        return true;
    }
    std::optional<TaskReport> ConfirmedReport()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return confirmedReport;
    }
    void DeliverPending()
    {
        std::string endpoint;
        std::string body;
        auto tail = std::make_shared<OutgoingTail>(*this);
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto registered = pluginEndpoints.find(metadata.binding.pluginInstanceId);
            endpoint = registered == pluginEndpoints.end() ? pluginEndpoint : registered->second;
            if (!published || connected || endpoint.empty() || stopping) {
                return;
            }
            m_outgoing.erase(
                std::remove_if(m_outgoing.begin(), m_outgoing.end(), [](const auto& weak) { return weak.expired(); }),
                m_outgoing.end()
            );
            m_outgoing.emplace_back(tail);
            ++m_outbound;
            tail->tracked = true;
            connected = true;
            body = std::move(bytes);
            ++connections;
        }
        TaskStreamContract contract;
        contract.request.requestId = metadata.requestId;
        contract.selection = metadata.selection;
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        contract.pluginInstanceId = metadata.binding.pluginInstanceId;
        contract.request.inputSize = body.size();
        contract.request.maxInputSize = 4 * payload::kChunkBytes;
        contract.request.maxResultSize = maxResultSize;
        contract.request.deadline = taskDeadline;
        TaskStreamSourceCallbacks callbacks;
        callbacks.resultReceived = [tail, beforeAck = beforeResultAcknowledgement](TaskReport report) {
            auto& node = tail->owner;
            {
                std::lock_guard<std::mutex> lock(node.mutex);
                node.received = true;
                node.receivedReport = report;
                node.changed.notify_all();
            }
            // 完整接管已经记录；ACK 门控在目录锁外等待，可同时独立关闭执行端。
            if (beforeAck) {
                beforeAck(report);
            }
        };
        callbacks.complete = [tail, completed = result](TaskOutcome outcome) {
            auto& node = tail->owner;
            {
                std::lock_guard<std::mutex> lock(node.mutex);
                // 本地交付失败且没有合法接管报告，只证明调用方放弃通信，不证明算法退出。
                if (!outcome.IsSucceeded() && !node.receivedReport) {
                    node.deliveryCancelled = true;
                }
                node.changed.notify_all();
            }
            completed->set_value(std::move(outcome));
        };
        auto channel = std::make_shared<brpc::Channel>();
        brpc::ChannelOptions options;
        options.max_retry = 0;
        options.timeout_ms = 3000;
        if (channel->Init(endpoint.c_str(), &options) != 0) {
            callbacks.complete(TaskOutcome::Failed(ExecutionCode::kUnavailable, "测试直接交付通道失败"));
            return;
        }
        auto wireAssignment = metadata;
        if (invalidAssignment) {
            wireAssignment.requestId.clear();
        }
        if (wrongPluginInstance) {
            wireAssignment.binding.pluginInstanceId = GenerateUuidV4();
        }
        BoundExecution execution{std::move(wireAssignment), payload::Payload(std::move(body)), taskDeadline};
        auto session = streams->Invoke(
            std::move(channel), *task::v13::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"),
            std::move(execution), std::move(contract), std::move(callbacks)
        );
        if (session) {
            auto cancel = session->Cancellation();
            bool closing;
            {
                std::lock_guard<std::mutex> lock(mutex);
                tail->cancel = cancel;
                closing = stopping;
            }
            if (closing) {
                cancel();
            }
        }
    }

    void ClaimExecution(
        google::protobuf::RpcController* controller, const task::v13::TaskReference* request,
        task::v13::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++authorizations;
        bool allowed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            allowed = connected && !authorized && !denyAuthorization && request->task_id() == metadata.binding.taskId;
            authorized = authorized || allowed;
            if (allowed) {
                m_activityRecords.at(metadata.binding.taskId).authorized = true;
            }
        }
        EXPECT_EQ(request->plugin_instance_id(), metadata.binding.pluginInstanceId);
        EXPECT_EQ(request->expected_node_instance_id(), instanceId);

        if (allowed) {
            response->set_remaining_timeout(RemainingTimeout());
        }
        if (allowed && dropFirstAuthorization && !authorizationResponseDropped) {
            authorizationResponseDropped = true;
            controller->SetFailed("模拟授权响应丢失");
        }
        if (!allowed) {
            response->mutable_error()->set_code(execution::v13::ExecutionError::NOT_DISPATCHED);
            response->mutable_error()->set_fact(execution::v13::ExecutionError::NOT_STARTED);
        }
    }
    void AcquireExecutionActivity(
        google::protobuf::RpcController*, const task::v13::ExecutionActivityRequest* request,
        task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ReplyActivity(*request, *response, task::v13::ExecutionActivityState::ACQUIRED);
    }
    void QueryExecutionActivity(
        google::protobuf::RpcController*, const task::v13::ExecutionActivityRequest* request,
        task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ReplyActivity(*request, *response, std::nullopt);
    }
    void ReleaseExecutionActivity(
        google::protobuf::RpcController*, const task::v13::ExecutionActivityRequest* request,
        task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ReplyActivity(*request, *response, task::v13::ExecutionActivityState::RELEASED);
    }
    void ReportTaskResult(
        google::protobuf::RpcController* controller, const task::v13::ReportTaskResultRequest* request,
        execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto attempt = ++reports;
            EXPECT_EQ(request->task_id(), metadata.binding.taskId);
            EXPECT_EQ(request->plugin_instance_id(), metadata.binding.pluginInstanceId);
            EXPECT_EQ(request->expected_node_instance_id(), instanceId);
            const auto decoded = protocol::v13::ReadTaskReport(
                request->outcome(), metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf
            );
            const auto* report = std::get_if<TaskReport>(&decoded);
            if (!report || !receivedReport || !SameReport(receivedReport.value(), *report)) {
                ++mismatchedReports;
                changed.notify_all();
                return;
            }
            if (rejectReports) {
                changed.notify_all();
                return;
            }
            if (dropFirstReport && attempt == 1) {
                reported = applyDroppedReport;
                if (reported) {
                    confirmedReport = *report;
                }
                changed.notify_all();
                controller->SetFailed("模拟结果确认响应丢失");
                return;
            }
            reported = true;
            confirmedReport = *report;
            changed.notify_all();
        }
        response->set_accepted(true);
    }
    void QueryTaskDelivery(
        google::protobuf::RpcController*, const task::v13::QueryTaskDeliveryRequest* request,
        task::v13::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++queries;
        EXPECT_EQ(request->task_id(), metadata.binding.taskId);
        EXPECT_EQ(request->expected_node_instance_id(), instanceId);

        std::lock_guard<std::mutex> lock(mutex);
        if (queryError.load()) {
            protocol::v13::WriteExecutionError(
                {execution_contract::ExecutionCode::kInstanceMismatch,
                 {},
                 {},
                 execution_contract::ExecutionFact::kMayContinue},
                "模拟查询实例失配", response->mutable_error()
            );
            changed.notify_all();
            return;
        }
        auto state = authorized ? task::v13::AUTHORIZED : task::v13::NOT_AUTHORIZED;
        if (reported) {
            state = task::v13::RESULT_CONFIRMED;
        } else if (deliveryCancelled) {
            state = task::v13::DELIVERY_CANCELLED;
        } else if (received) {
            state = task::v13::RESULT_RECEIVED;
        }
        response->set_state(state);
        changed.notify_all();
    }
    std::string instanceId = GenerateUuidV4();
    std::shared_ptr<std::promise<TaskOutcome>> result = std::make_shared<std::promise<TaskOutcome>>();
    std::atomic<int> connections{0};
    std::atomic<int> authorizations{0};
    std::atomic<int> reports{0};
    std::atomic<int> queries{0};
    std::atomic<int> mismatchedReports{0};
    std::function<void(const TaskReport&)> beforeResultAcknowledgement;
    bool invalidAssignment = false;
    std::chrono::milliseconds taskTimeout{3000};
    std::size_t maxResultSize = 4 * payload::kChunkBytes;  ///< 测试选定操作的固定结果配置。
    bool wrongPluginInstance = false;
    bool denyAuthorization = false;
    bool dropFirstReport = false;
    bool applyDroppedReport = false;
    bool dropFirstAuthorization = false;
    std::atomic<bool> rejectReports{false};
    std::atomic<bool> queryError{false};

private:
    struct ActivityRecord
    {
        std::string pluginInstanceId;
        bool authorized = false;
        std::uint64_t sequence = 0;
        task::v13::ExecutionActivityState::Phase phase = task::v13::ExecutionActivityState::RELEASED;
    };
    /** @brief 测试来源只提供准确许可回执；双层容量由正式节点测试覆盖。 */
    void ReplyActivity(
        const task::v13::ExecutionActivityRequest& request, task::v13::ExecutionActivityResponse& response,
        std::optional<task::v13::ExecutionActivityState::Phase> change
    )
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = m_activityRecords.find(request.execution().task_id());
        if (found == m_activityRecords.end() || !found->second.authorized || request.sequence() == 0 ||
            found->second.pluginInstanceId != request.execution().plugin_instance_id() ||
            request.execution().expected_node_instance_id() != instanceId) {
            response.mutable_error()->set_code(execution::v13::ExecutionError::INVALID_ARGUMENT);
            response.mutable_error()->set_message("测试活动许可引用或授权非法");
            return;
        }
        auto& record = found->second;
        const auto sequence = request.sequence();
        if (change && sequence >= record.sequence) {
            if (sequence > record.sequence || *change == task::v13::ExecutionActivityState::RELEASED) {
                record.sequence = sequence;
                record.phase = *change;
            }
        }
        auto* state = response.mutable_state();
        state->set_sequence(sequence);
        state->set_phase(sequence < record.sequence ? task::v13::ExecutionActivityState::RELEASED : record.phase);
    }
    struct OutgoingTail
    {
        explicit OutgoingTail(DirectDeliveryNode& node)
            : owner(node)
        {
        }
        ~OutgoingTail()
        {
            if (tracked) {
                std::lock_guard<std::mutex> lock(owner.mutex);
                --owner.m_outbound;
                owner.changed.notify_all();
            }
        }
        DirectDeliveryNode& owner;
        bool tracked = false;
        std::function<void()> cancel;
    };
    static bool SameReport(const TaskReport& left, const TaskReport& right)
    {
        if (left.value.index() != right.value.index() || left.message != right.message) {
            return false;
        }
        if (const auto* delivered = std::get_if<TaskDelivered>(&left.value)) {
            const auto& repeated = std::get<TaskDelivered>(right.value);
            return delivered->encoding == repeated.encoding && delivered->size == repeated.size &&
                   delivered->receipt.target == repeated.receipt.target &&
                   delivered->receipt.operation == repeated.receipt.operation &&
                   delivered->receipt.pluginInstanceId == repeated.receipt.pluginInstanceId;
        }
        const auto& failure = std::get<execution_contract::ExecutionFailure>(left.value);
        const auto& repeated = std::get<execution_contract::ExecutionFailure>(right.value);
        return failure.code == repeated.code && failure.fact == repeated.fact &&
               failure.diagnostics == repeated.diagnostics && failure.externalCode == repeated.externalCode;
    }
    std::uint64_t RemainingTimeout() const
    {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(taskDeadline - Clock::now()).count();
        return remaining > 0 ? static_cast<std::uint64_t>(remaining) : 0;
    }
    std::mutex m_closeMutex;
    bool m_serverStopped = false;
    std::size_t m_outbound = 0;
    std::vector<std::weak_ptr<OutgoingTail>> m_outgoing;
    Clock::time_point taskDeadline;
    std::shared_ptr<TaskStream> streams;
    brpc::Server server;
    std::mutex mutex;
    std::condition_variable changed;
    execution_contract::ExecutionAssignment metadata;
    std::string bytes;
    bool published = false;
    bool received = false;
    bool deliveryCancelled = false;
    bool reported = false;
    bool stopping = false;
    bool connected = false;
    bool authorized = false;
    std::optional<TaskReport> receivedReport;
    std::optional<TaskReport> confirmedReport;
    bool authorizationResponseDropped = false;
    std::string pluginEndpoint;
    std::unordered_map<std::string, std::string> pluginEndpoints;
    std::unordered_map<std::string, ActivityRecord> m_activityRecords;
};

}  // namespace dcp::test
#endif
