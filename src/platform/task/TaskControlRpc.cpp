#include "TaskControlRpc.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "TaskCoordinator.h"
#include "TaskPublication.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool TaskControlRpc::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (server.AddService(static_cast<task::v13::TaskControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        return false;
    }
    return !registerSharedTaskServices ||
           (server.AddService(static_cast<workflow::v13::WorkflowService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
                0 &&
            server.AddService(
                static_cast<execution::v13::ExecutionReportService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) == 0);
}

TaskControlRpc::TaskControlRpc(
    TaskCoordinator& tasks, TaskPublication& publication, std::string controlInstanceId, std::size_t maxInputSize
)
    : m_tasks(tasks)
    , m_publication(publication)
    , m_controlInstanceId(std::move(controlInstanceId))
    , m_maxInputSize(maxInputSize)
{
    if (!IsValidUuid(m_controlInstanceId)) {
        throw std::invalid_argument("执行授权 RPC 的进程身份无效");
    }
}

void TaskControlRpc::CloseStreams()
{
    m_relay.Close();
}
bool TaskControlRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}
void TaskControlRpc::InvokeChildStream(
    google::protobuf::RpcController* controller, const workflow::v13::ChildTaskHeader* request,
    workflow::v13::ChildTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    const auto receivedAt = TaskTimePoint::clock::now();
    response->Clear();

    std::shared_ptr<TaskRelay::Session> session;
    const auto failure = [](execution_contract::ExecutionCode code, std::string message) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            std::move(message)
        };
    };
    const auto reject = [&](TaskReport report) {
        if (session) {
            if (auto classified = session->RejectHandshake(report)) {
                report = std::move(*classified);
            }
            // 取消已领取完成权时不再运行政策，但仍须提供合法的握手失败回复。
        } else if (auto* stream = dynamic_cast<brpc::Controller*>(controller); stream && stream->has_remote_stream()) {
            const auto budget = request ? request->remaining_timeout() : 1000;
            const auto remaining = std::max<std::uint64_t>(1, std::min<std::uint64_t>(budget, 120000));
            if (!m_relay.AcceptRejected(*stream, receivedAt + std::chrono::milliseconds(remaining))) {
                stream->SetFailed(brpc::EOVERCROWDED, "子任务拒绝握手的流容量已满");
                return;
            }
        }
        protocol::v13::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(report.value), std::move(report.message),
            response->mutable_error()
        );
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !request) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "控制端子任务流端口未就绪"));
            return;
        }
        std::string error;
        auto metadata = protocol::v13::ReadChildMetadata(*request, receivedAt, error);
        if (!metadata) {
            reject(failure(execution_contract::ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        const auto inputSize = TaskStream::ReadInputSize(*transport, m_maxInputSize, error);
        if (!inputSize) {
            reject(failure(execution_contract::ExecutionCode::kInvalidArgument, "输入流头非法：" + error));
            return;
        }
        metadata->request.inputSize = *inputSize;

        if (request->expected_instance_id() != m_controlInstanceId ||
            request->requester_instance_id() != metadata->caller.nodeInstanceId) {
            reject(failure(execution_contract::ExecutionCode::kInstanceMismatch, "子任务流的控制代次或父节点来源不符"));
            return;
        }
        metadata->controlInstanceId = m_controlInstanceId;
        auto prepared = m_publication.PrepareChildStream(std::move(*metadata));
        if (auto* rejected = std::get_if<TaskReport>(&prepared)) {
            reject(std::move(*rejected));
            return;
        }
        auto dispatch = std::get<TaskRelay::Dispatch>(std::move(prepared));
        const auto& initial = std::get<TaskStreamContract>(dispatch.contract);
        session = m_relay.Accept(*transport, initial, dispatch.callbacks);
        if (!session || !dispatch.open) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "子任务中转容量或派发端口不可用"));
            return;
        }
        auto opened = dispatch.open(*session);
        if (auto* rejected = std::get_if<TaskReport>(&opened)) {
            reject(std::move(*rejected));
            return;
        }
        auto contract = std::get<TaskStreamContract>(std::move(opened));
        if (!session->BindContract(contract) || !session->ConfirmHandshake()) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "子任务合同绑定或两端握手确认失败"));
            return;
        }
        response->mutable_selected()->mutable_target()->set_plugin_id(contract.selection.release.pluginId);
        response->mutable_selected()->mutable_target()->set_exact_version(contract.selection.release.version);
        response->mutable_selected()->mutable_target()->set_operation(contract.selection.operation);
        response->mutable_selected()->set_input_encoding(protocol::v13::WritePayloadEncoding(contract.inputEncoding));
        response->mutable_selected()->set_output_encoding(protocol::v13::WritePayloadEncoding(contract.outputEncoding));
        response->mutable_selected()->set_plugin_instance_id(contract.pluginInstanceId);
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   contract.request.deadline - TaskTimePoint::clock::now()
        )
                                   .count();
        if (remaining <= 0) {
            reject(failure(execution_contract::ExecutionCode::kTimeout, "子任务流握手结束时已超期"));
            return;
        }
        response->mutable_selected()->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
        response->mutable_selected()->set_max_result_size(contract.request.maxResultSize);
    } catch (...) {
        reject(failure(execution_contract::ExecutionCode::kInternal, "控制端子任务流握手发生异常"));
    }
}

void TaskControlRpc::ConfirmTaskBinding(
    google::protobuf::RpcController* controller, const task::v13::TaskAssignment* request,
    task::v13::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    try {
        const auto receivedAt = TaskTimePoint::clock::now();
        const auto reject = [response](execution_contract::ExecutionOutcome failure) {
            protocol::v13::WriteExecutionError(
                std::get<execution_contract::ExecutionFailure>(failure.value), std::move(failure.message),
                response->mutable_error()
            );
        };
        std::string error;
        auto metadata = request ? protocol::v13::ReadAssignment(*request, error) : std::nullopt;
        if (!metadata) {
            reject(execution_contract::ExecutionOutcome::Failed(
                execution_contract::ExecutionCode::kInvalidArgument, "任务确认元数据非法：" + error
            ));
            return;
        }
        if (metadata->binding.controlInstanceId != m_controlInstanceId) {
            reject(execution_contract::ExecutionOutcome::Failed(
                execution_contract::ExecutionCode::kInstanceMismatch, "任务确认目的进程已更换"
            ));
            return;
        }
        auto deadline = receivedAt + std::chrono::milliseconds(request->remaining_timeout());
        auto failure = m_tasks.ConfirmTaskBinding(*metadata, deadline);
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - TaskTimePoint::clock::now()).count();
        if (failure) {
            reject(std::move(*failure));
            return;
        }
        if (left <= 0) {
            reject(execution_contract::ExecutionOutcome::Failed(
                execution_contract::ExecutionCode::kTimeout, "绑定确认返回前期限已到"
            ));
            return;
        }
        response->set_remaining_timeout(static_cast<std::uint64_t>(left));
    } catch (...) {
        if (controller) {
            controller->SetFailed("任务确认边界异常");
        }
    }
}

void TaskControlRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v13::ExecutionStateReport* request,
    execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto state = request ? protocol::v13::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || request->reporter_instance_id().empty() || request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void TaskControlRpc::CancelChild(
    google::protobuf::RpcController*, const workflow::v13::CancelChildRequest* request,
    execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    if (!request || request->child_request_id().empty() || request->child_request_id().size() > 128 ||
        request->requester_instance_id().empty() || request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelChild(
        request->caller_task_id(), request->child_request_id(), request->requester_instance_id(),
        request->caller_plugin_instance_id()
    ));
}
}  // namespace dcp
