/** @brief 测试的有限订阅来源；使用正式TaskStream，保留可注入的确认及编码错误。 */
#ifndef DCP_TEST_SUPPORT_SUBSCRIPTION_NODE_H
#define DCP_TEST_SUPPORT_SUBSCRIPTION_NODE_H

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
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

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
class SubscriptionNode final : public task::v11::PluginTaskService,
                               public node::v11::PluginRegistrationService,
                               public execution::v11::ExecutionReportService,
                               public workflow::v11::WorkflowService
{
public:
    explicit SubscriptionNode(std::shared_ptr<TaskStream> streams, std::string nodeId = GenerateUuidV4())
        : streams(std::move(streams))
    {
        instanceId = std::move(nodeId);
        if (server.AddService(static_cast<task::v11::PluginTaskService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            server.AddService(
                static_cast<node::v11::PluginRegistrationService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
            server.AddService(
                static_cast<execution::v11::ExecutionReportService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
            server.AddService(static_cast<workflow::v11::WorkflowService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
                0 ||
            server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("测试订阅节点启动失败");
        }
    }
    ~SubscriptionNode() override
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            changed.notify_all();
        }
        server.Stop(0);
        server.Join();
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(server.listen_address().port); }
    void Publish(execution_contract::ExecutionAssignment value, std::string body)
    {
        std::lock_guard<std::mutex> lock(mutex);
        metadata = std::move(value);
        taskDeadline = Clock::now() + taskTimeout;
        bytes = std::move(body);
        offered = false;
        published = true;
        received = false;
        deliveryCancelled = false;
        receivedReport.reset();
        confirmedReport.reset();
        reported = false;
        authorized = false;
        connected = false;
        offerFetchId.clear();
        changed.notify_all();
    }
    void RegisterPlugin(
        google::protobuf::RpcController*, const common::v11::PluginInstanceAdvertisement*,
        common::v11::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_success(true);
    }
    void PluginHeartbeat(
        google::protobuf::RpcController*, const common::v11::PluginHeartbeatRequest*,
        common::v11::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_registered(true);
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v11::ExecutionStateReport*,
        execution::v11::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const workflow::v11::CancelChildRequest*,
        execution::v11::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_accepted(true);
    }
    bool Wait(std::function<bool()> ready)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 3s, std::move(ready));
    }
    std::optional<TaskReport> ConfirmedReport()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return confirmedReport;
    }
    void FetchTask(
        google::protobuf::RpcController* controller, const task::v11::FetchTaskRequest* request,
        task::v11::FetchTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++fetches;

        response->set_node_instance_id(instanceId);
        response->set_no_task(true);
        std::unique_lock<std::mutex> lock(mutex);
        waitingInstance = request->plugin_instance_id();
        waitingFetchId = request->fetch_id();
        changed.notify_all();
        const auto ready = [&] {
            return published && !offered && request->plugin_instance_id() == metadata.binding.pluginInstanceId;
        };
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(std::min<std::uint32_t>(30000, request->wait_timeout()));
        while (!stopping && !ready() && !controller->IsCanceled() && Clock::now() < deadline) {
            changed.wait_until(lock, std::min(deadline, Clock::now() + 20ms));
        }
        waitingInstance.clear();
        waitingFetchId.clear();
        if (ready() && !stopping && !controller->IsCanceled()) {
            offered = true;
            offerFetchId = request->fetch_id();
            WriteOffer(*response);
            if (dropFirstFetch && !fetchResponseDropped) {
                fetchResponseDropped = true;
                controller->SetFailed("模拟领取响应丢失");
            }
        }
    }
    void QueryTaskOffer(
        google::protobuf::RpcController*, const task::v11::QueryTaskOfferRequest* request,
        task::v11::FetchTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++offerQueries;

        response->set_node_instance_id(instanceId);
        response->set_no_task(true);
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping || request->fetch_id().empty() ||
            (!request->expected_node_instance_id().empty() && request->expected_node_instance_id() != instanceId)) {
            return;
        }
        if (offered && !connected && request->plugin_instance_id() == metadata.binding.pluginInstanceId &&
            request->fetch_id() == offerFetchId) {
            WriteOffer(*response);
        } else {
            if (request->plugin_instance_id() == waitingInstance && request->fetch_id() == waitingFetchId) {
                response->set_fetch_pending(true);
            }
        }
        changed.notify_all();
    }
    void FetchTaskStream(
        google::protobuf::RpcController* raw, const task::v11::TaskReference* request,
        task::v11::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++connections;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!offered || connected || request->task_id() != metadata.binding.taskId) {
                return;
            }
            connected = true;
        }
        EXPECT_EQ(request->plugin_instance_id(), metadata.binding.pluginInstanceId);
        EXPECT_EQ(request->expected_node_instance_id(), instanceId);

        TaskStreamContract contract;
        contract.request.requestId = metadata.requestId;
        contract.selection = metadata.selection;
        contract.inputEncoding = PayloadEncoding::kProtobuf;
        contract.outputEncoding = PayloadEncoding::kProtobuf;
        contract.pluginInstanceId = metadata.binding.pluginInstanceId;
        contract.request.inputSize = bytes.size();
        contract.request.maxInputSize = 4 * payload::kChunkBytes;
        contract.request.maxResultSize = metadata.maxResultSize;
        contract.request.deadline = taskDeadline;
        TaskStreamSourceCallbacks callbacks;
        callbacks.resultReceived = [this, beforeAck = beforeResultAcknowledgement](TaskReport report) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                received = true;
                receivedReport = report;
                changed.notify_all();
            }
            // 完整接管已经记录；ACK 门控在目录锁外等待，可同时独立关闭执行端。
            if (beforeAck) {
                beforeAck(report);
            }
        };
        callbacks.complete = [this, completed = result](TaskOutcome outcome) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                // 本地交付失败且没有合法接管报告，只证明调用方放弃通信，不证明算法退出。
                if (!outcome.IsSucceeded() && !receivedReport) {
                    deliveryCancelled = true;
                }
                changed.notify_all();
            }
            completed->set_value(std::move(outcome));
        };
        auto session = streams->AcceptSource(
            *static_cast<brpc::Controller*>(raw), std::move(contract), payload::Payload(std::move(bytes)),
            std::move(callbacks)
        );
        if (session) {
            response->set_remaining_timeout(RemainingTimeout());
        } else {
            response->mutable_error()->set_code(execution::v11::ExecutionError::UNAVAILABLE);
        }
        guard.release()->Run();
        if (session) {
            session->StartInput();
        }
    }
    void ClaimExecution(
        google::protobuf::RpcController* controller, const task::v11::TaskReference* request,
        task::v11::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++authorizations;
        bool allowed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            allowed = connected && !authorized && !denyAuthorization && request->task_id() == metadata.binding.taskId;
            authorized = authorized || allowed;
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
            response->mutable_error()->set_code(execution::v11::ExecutionError::NOT_DISPATCHED);
            response->mutable_error()->set_fact(execution::v11::ExecutionError::NOT_STARTED);
        }
    }
    void ReportTaskResult(
        google::protobuf::RpcController* controller, const task::v11::ReportTaskResultRequest* request,
        execution::v11::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto attempt = ++reports;
            EXPECT_EQ(request->task_id(), metadata.binding.taskId);
            EXPECT_EQ(request->plugin_instance_id(), metadata.binding.pluginInstanceId);
            EXPECT_EQ(request->expected_node_instance_id(), instanceId);
            auto status = protocol::v11::TaskReportReadStatus::kInvalid;
            const auto report = protocol::v11::ReadTaskReport(
                request->outcome(), metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf,
                metadata.maxResultSize, &status
            );
            if (status != protocol::v11::TaskReportReadStatus::kValid || !receivedReport ||
                !SameReport(receivedReport.value(), report)) {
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
                    confirmedReport = report;
                }
                changed.notify_all();
                controller->SetFailed("模拟结果确认响应丢失");
                return;
            }
            reported = true;
            confirmedReport = report;
            changed.notify_all();
        }
        response->set_accepted(true);
    }
    void QueryTaskDelivery(
        google::protobuf::RpcController*, const task::v11::QueryTaskDeliveryRequest* request,
        task::v11::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++queries;
        EXPECT_EQ(request->task_id(), metadata.binding.taskId);
        EXPECT_EQ(request->expected_node_instance_id(), instanceId);

        std::lock_guard<std::mutex> lock(mutex);
        if (queryError.load()) {
            protocol::v11::WriteExecutionError(
                {execution_contract::ExecutionCode::kInstanceMismatch,
                 {},
                 {},
                 execution_contract::ExecutionFact::kMayContinue},
                "模拟查询实例失配", response->mutable_error()
            );
            changed.notify_all();
            return;
        }
        auto state = authorized ? task::v11::AUTHORIZED : task::v11::NOT_AUTHORIZED;
        if (reported) {
            state = task::v11::RESULT_CONFIRMED;
        } else if (deliveryCancelled) {
            state = task::v11::DELIVERY_CANCELLED;
        } else if (received) {
            state = task::v11::RESULT_RECEIVED;
        }
        response->set_state(state);
        changed.notify_all();
    }
    std::string instanceId = GenerateUuidV4();
    std::shared_ptr<std::promise<TaskOutcome>> result = std::make_shared<std::promise<TaskOutcome>>();
    std::atomic<int> fetches{0};
    std::atomic<int> connections{0};
    std::atomic<int> authorizations{0};
    std::atomic<int> reports{0};
    std::atomic<int> queries{0};
    std::atomic<int> offerQueries{0};
    std::atomic<int> mismatchedReports{0};
    std::function<void(const TaskReport&)> beforeResultAcknowledgement;
    bool invalidAssignment = false;
    std::chrono::milliseconds taskTimeout{3000};
    bool wrongPluginInstance = false;
    bool denyAuthorization = false;
    bool dropFirstReport = false;
    bool applyDroppedReport = false;
    bool dropFirstFetch = false;
    bool dropFirstAuthorization = false;
    std::atomic<bool> rejectReports{false};
    std::atomic<bool> queryError{false};

private:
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
    void WriteOffer(task::v11::FetchTaskResponse& response) const
    {
        protocol::v11::WriteAssignment(metadata, taskDeadline, response.mutable_task());
        if (invalidAssignment) {
            response.mutable_task()->set_max_result_size(0);
        }
        if (wrongPluginInstance) {
            response.mutable_task()->mutable_binding()->set_plugin_instance_id(GenerateUuidV4());
        }
    }
    std::uint64_t RemainingTimeout() const
    {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(taskDeadline - Clock::now()).count();
        return remaining > 0 ? static_cast<std::uint64_t>(remaining) : 0;
    }
    Clock::time_point taskDeadline;
    std::shared_ptr<TaskStream> streams;
    brpc::Server server;
    std::mutex mutex;
    std::condition_variable changed;
    execution_contract::ExecutionAssignment metadata;
    std::string bytes;
    bool published = false;
    bool offered = false;
    bool received = false;
    bool deliveryCancelled = false;
    bool reported = false;
    bool stopping = false;
    bool connected = false;
    bool authorized = false;
    std::optional<TaskReport> receivedReport;
    std::optional<TaskReport> confirmedReport;
    bool fetchResponseDropped = false;
    bool authorizationResponseDropped = false;
    std::string offerFetchId;
    std::string waitingInstance;
    std::string waitingFetchId;
};

}  // namespace dcp::test
#endif
