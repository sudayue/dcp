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

#include "infra/identity/Uuid.h"
#include "plugin_registration_v9.pb.h"
#include "task_v9.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp::test {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;
class SubscriptionNode final : public task::v9::TaskInvocationService, public node::v9::PluginRegistrationService
{
public:
    explicit SubscriptionNode(std::shared_ptr<TaskStream> streams, std::string nodeId = GenerateUuidV4())
        : streams(std::move(streams))
    {
        instanceId = std::move(nodeId);
        if (server.AddService(static_cast<task::v9::TaskInvocationService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
                0 ||
            server.AddService(
                static_cast<node::v9::PluginRegistrationService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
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
    void Publish(execution_contract::ExecutionAuthorization value, std::string body)
    {
        std::lock_guard<std::mutex> lock(mutex);
        metadata = std::move(value);
        bytes = std::move(body);
        offered = false;
        published = true;
        received = false;
        reported = false;
        authorized = false;
        connected = false;
        offerFetchId.clear();
        changed.notify_all();
    }
    void RegisterPlugin(
        google::protobuf::RpcController*, const node::v9::RegisterPluginRequest*,
        node::v9::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(9);
        response->set_success(true);
    }
    void PluginHeartbeat(
        google::protobuf::RpcController*, const node::v9::PluginHeartbeatRequest*,
        node::v9::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(9);
        response->set_registered(true);
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v9::ExecutionStateReport*,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(9);
        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const task::v9::CancelChildRequest*,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(9);
        response->set_accepted(true);
    }
    bool Wait(std::function<bool()> ready)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 3s, std::move(ready));
    }
    void FetchTask(
        google::protobuf::RpcController* controller, const task::v9::FetchTaskRequest* request,
        task::v9::FetchTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++fetches;
        response->set_protocol_version(9);
        response->set_node_instance_id(instanceId);
        std::unique_lock<std::mutex> lock(mutex);
        waitingInstance = request->plugin_instance_id();
        waitingFetchId = request->fetch_id();
        changed.notify_all();
        const auto ready = [&] {
            return published && !offered && request->plugin_instance_id() == metadata.binding.pluginInstanceId;
        };
        const auto deadline =
            Clock::now() + std::chrono::milliseconds(std::min<std::uint32_t>(30000, request->wait_timeout_ms()));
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
        google::protobuf::RpcController*, const task::v9::FetchTaskRequest* request,
        task::v9::FetchTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++offerQueries;
        response->set_protocol_version(9);
        response->set_node_instance_id(instanceId);
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping || request->fetch_id().empty() ||
            (!request->expected_node_instance_id().empty() && request->expected_node_instance_id() != instanceId)) {
            return;
        }
        if (offered && !connected && request->plugin_instance_id() == metadata.binding.pluginInstanceId &&
            request->fetch_id() == offerFetchId) {
            WriteOffer(*response);
        } else {
            response->set_fetch_pending(
                request->plugin_instance_id() == waitingInstance && request->fetch_id() == waitingFetchId
            );
        }
        changed.notify_all();
    }
    void FetchTaskStream(
        google::protobuf::RpcController* raw, const task_stream::v9::TaskStreamOpenRequest* request,
        task_stream::v9::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++connections;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!offered || connected || request->invocation().binding().task_id() != metadata.binding.taskId) {
                response->set_protocol_version(9);
                return;
            }
            connected = true;
        }
        EXPECT_EQ(request->invocation().requester_instance_id(), metadata.binding.pluginInstanceId);
        EXPECT_EQ(request->invocation().expected_instance_id(), instanceId);
        response->set_protocol_version(9);
        TaskStreamContext context;
        context.requestId = metadata.requestId;
        context.selection = metadata.selection;
        context.inputEncoding = metadata.inputEncoding;
        context.outputEncoding = PayloadEncoding::kProtobuf;
        context.pluginInstanceId = metadata.binding.pluginInstanceId;
        context.inputBytes = bytes.size();
        context.maxInputBytes = 4 * payload::kChunkBytes;
        context.maxResultBytes = metadata.maxResultBytes;
        context.deadline = Clock::now() + std::chrono::milliseconds(metadata.remainingTimeoutMs);
        auto session = streams->AcceptSource(
            *static_cast<brpc::Controller*>(raw), std::move(context), payload::Payload(std::move(bytes)),
            [this, completed = result](TaskOutcome outcome) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    received = true;
                    changed.notify_all();
                }
                completed->set_value(std::move(outcome));
            }
        );
        response->set_accepted(session != nullptr);
        guard.release()->Run();
        if (session) {
            session->StartInput();
        }
    }
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v9::AuthorizeExecutionRequest* request,
        task::v9::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++authorizations;
        bool allowed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            allowed = connected && !authorized && !denyAuthorization &&
                      request->binding().task_id() == metadata.binding.taskId;
            authorized = authorized || allowed;
        }
        EXPECT_EQ(request->requester_instance_id(), metadata.binding.pluginInstanceId);
        EXPECT_EQ(request->input_bytes(), metadata.inputBytes);
        response->set_protocol_version(9);
        response->set_authorized(allowed);
        response->set_remaining_timeout_ms(request->remaining_timeout_ms());
        if (allowed && dropFirstAuthorization && !authorizationResponseDropped) {
            authorizationResponseDropped = true;
            controller->SetFailed("模拟授权响应丢失");
        }
        if (!allowed) {
            response->mutable_error()->set_code(execution::v9::ExecutionError::NOT_DISPATCHED);
            response->mutable_error()->set_execution_not_started(true);
        }
    }
    void ReportTaskResult(
        google::protobuf::RpcController* controller, const task::v9::ReportTaskResultRequest* request,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(9);
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto attempt = ++reports;
            EXPECT_EQ(request->task_id(), metadata.binding.taskId);
            EXPECT_EQ(request->plugin_instance_id(), metadata.binding.pluginInstanceId);
            EXPECT_EQ(request->expected_node_instance_id(), instanceId);
            if (rejectReports) {
                changed.notify_all();
                return;
            }
            if (dropFirstReport && attempt == 1) {
                reported = applyDroppedReport;
                changed.notify_all();
                controller->SetFailed("模拟结果确认响应丢失");
                return;
            }
            reported = true;
            changed.notify_all();
        }
        response->set_accepted(true);
    }
    void QueryTaskDelivery(
        google::protobuf::RpcController*, const task::v9::QueryTaskDeliveryRequest* request,
        task::v9::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++queries;
        EXPECT_EQ(request->task_id(), metadata.binding.taskId);
        EXPECT_EQ(request->expected_node_instance_id(), instanceId);
        response->set_protocol_version(9);
        response->set_found(true);
        std::lock_guard<std::mutex> lock(mutex);
        response->set_execution_authorized(authorized);
        auto state = task::v9::AUTHORIZED;
        if (reported) {
            state = task::v9::RESULT_CONFIRMED;
        } else if (received) {
            state = task::v9::RESULT_RECEIVED;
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
    common::v9::PayloadEncoding outputEncoding = common::v9::PROTOBUF;
    std::optional<int> unknownOutputEncoding;
    bool wrongPluginInstance = false;
    bool denyAuthorization = false;
    bool dropFirstReport = false;
    bool applyDroppedReport = false;
    bool dropFirstFetch = false;
    bool dropFirstAuthorization = false;
    std::atomic<bool> rejectReports{false};

private:
    void WriteOffer(task::v9::FetchTaskResponse& response) const
    {
        protocol::v9::WriteStreamAuthorization(metadata, metadata.binding.pluginInstanceId, response.mutable_task());
        response.set_output_encoding(outputEncoding);
        if (unknownOutputEncoding) {
            response.GetReflection()->SetEnumValue(
                &response, response.GetDescriptor()->FindFieldByName("output_encoding"), *unknownOutputEncoding
            );
        }
        if (wrongPluginInstance) {
            response.mutable_task()->set_expected_instance_id(GenerateUuidV4());
        }
    }
    std::shared_ptr<TaskStream> streams;
    brpc::Server server;
    std::mutex mutex;
    std::condition_variable changed;
    execution_contract::ExecutionAuthorization metadata;
    std::string bytes;
    bool published = false;
    bool offered = false;
    bool received = false;
    bool reported = false;
    bool stopping = false;
    bool connected = false;
    bool authorized = false;
    bool fetchResponseDropped = false;
    bool authorizationResponseDropped = false;
    std::string offerFetchId;
    std::string waitingInstance;
    std::string waitingFetchId;
};

}  // namespace dcp::test
#endif
