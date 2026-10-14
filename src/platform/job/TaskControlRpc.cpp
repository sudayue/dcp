#include "TaskControlRpc.h"

#include <algorithm>
#include <limits>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "TaskCoordinator.h"
#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool TaskControlRpc::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (server.AddService(static_cast<task::v10::TaskControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        return false;
    }
    return !registerSharedTaskServices ||
           (server.AddService(static_cast<workflow::v10::WorkflowService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
                0 &&
            server.AddService(
                static_cast<execution::v10::ExecutionReportService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) == 0);
}

TaskControlRpc::TaskControlRpc(
    TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputSize, PrepareDispatch prepareDispatch
)
    : m_tasks(tasks)
    , m_controlInstanceId(std::move(controlInstanceId))
    , m_invocationRpc(
          m_controlInstanceId, maxInputSize,
          [&tasks](execution_contract::ExecutionAuthorization& metadata) { return tasks.ConfirmTaskBinding(metadata); }
      )
    , m_maxInputSize(maxInputSize)
    , m_prepareDispatch(std::move(prepareDispatch))
{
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
    google::protobuf::RpcController* controller, const workflow::v10::ChildTaskHeader* request,
    workflow::v10::ChildTaskResponse* response, google::protobuf::Closure* done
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
            session->RejectHandshake(report);
        } else if (auto* stream = dynamic_cast<brpc::Controller*>(controller); stream && stream->has_remote_stream()) {
            const auto budget = request ? request->remaining_timeout() : 1000;
            const auto remaining = std::max<std::uint64_t>(1, std::min<std::uint64_t>(budget, 120000));
            if (!m_relay.AcceptRejected(*stream, receivedAt + std::chrono::milliseconds(remaining))) {
                stream->SetFailed(brpc::EOVERCROWDED, "子任务拒绝握手的流容量已满");
                return;
            }
        }
        task::v10::DeliveryOutcome encoded;
        protocol::v10::WriteTaskReport(
            "", {}, {}, {},
            {std::get<execution_contract::ExecutionFailure>(std::move(report.value)), std::move(report.message)},
            &encoded
        );
        *response->mutable_error() = std::move(*encoded.mutable_error());
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !request || !m_prepareDispatch) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "控制端子任务流端口未就绪"));
            return;
        }
        std::string error;
        auto metadata = protocol::v10::ReadChildMetadata(*request, m_maxInputSize, error);
        if (!metadata) {
            reject(failure(execution_contract::ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        if (request->expected_instance_id() != m_controlInstanceId ||
            metadata->requesterInstanceId != metadata->expectedNodeInstanceId) {
            reject(failure(execution_contract::ExecutionCode::kInstanceMismatch, "子任务流的控制代次或父节点来源不符"));
            return;
        }
        metadata->expectedControlInstanceId = m_controlInstanceId;
        TaskStreamChildRequest child;
        child.request = {
            metadata->call.requestId, metadata->call.inputSize, m_maxInputSize, metadata->call.maxResultSize,
            receivedAt + std::chrono::milliseconds(metadata->call.remainingTimeout)
        };
        child.requestedSelection = metadata->call.selection;
        if (metadata->call.inputEncoding != PayloadEncoding::kUnspecified) {
            child.inputEncoding = metadata->call.inputEncoding;
        }
        auto prepared = PrepareChildStream(*metadata, std::move(child));
        if (auto* rejected = std::get_if<TaskReport>(&prepared)) {
            reject(std::move(*rejected));
            return;
        }
        auto dispatch = std::get<Dispatch>(std::move(prepared));
        const auto& initial = std::get<TaskStreamContract>(dispatch.contract);
        session = m_relay.Accept(*transport, initial, dispatch.callbacks);
        if (!session || !dispatch.open) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "子任务中转容量或派发端口不可用"));
            return;
        }
        auto opened = dispatch.open(*session);
        if (auto* rejected = std::get_if<TaskReport>(&opened)) {
            if (dispatch.callbacks.classifyFailure) {
                *rejected = dispatch.callbacks.classifyFailure(std::move(*rejected));
            }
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
        response->mutable_selected()->mutable_target()->set_package_digest(contract.selection.release.packageDigest);
        response->mutable_selected()->mutable_target()->set_operation(contract.selection.operation);
        response->mutable_selected()->set_input_encoding(protocol::v10::WritePayloadEncoding(contract.inputEncoding));
        response->mutable_selected()->set_output_encoding(protocol::v10::WritePayloadEncoding(contract.outputEncoding));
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
    } catch (...) {
        reject(failure(execution_contract::ExecutionCode::kInternal, "控制端子任务流握手发生异常"));
    }
}

std::variant<TaskControlRpc::Dispatch, TaskReport> TaskControlRpc::PrepareChildStream(
    execution_contract::ChildCallMetadata metadata, TaskStreamChildRequest child
)
{
    if (!m_prepareDispatch) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                execution_contract::ExecutionCode::kUnavailable,
                {},
                std::nullopt,
                execution_contract::ExecutionFact::kNotStarted
            },
            "子任务流派发端口未装配"
        };
    }
    auto prepared = m_tasks.PrepareChildTask(std::move(metadata), child.request.deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        return std::move(*failure);
    }
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto* operation =
        FindPluginOperation(task->Target().descriptor.operations, task->Metadata().selection.operation);
    TaskStreamContract contract;
    contract.request = std::move(child.request);
    contract.request.requestId = task->Metadata().requestId;
    contract.selection = task->Metadata().selection;
    contract.inputEncoding = task->Metadata().inputEncoding;
    contract.request.inputSize = task->Metadata().inputSize;
    contract.request.maxResultSize = task->Metadata().maxResultSize;
    contract.outputEncoding = operation->outputEncoding;
    contract.pluginInstanceId = task->Metadata().binding.pluginInstanceId;
    contract.request.deadline = task->Deadline();
    auto dispatching = m_prepareDispatch(task->Target(), task->Metadata(), contract);
    if (auto* failure = std::get_if<TaskReport>(&dispatching)) {
        task->Complete(*failure);
        return std::move(*failure);
    }
    auto dispatch = std::get<Dispatch>(std::move(dispatching));
    dispatch.contract = contract;
    if (!dispatch.open) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                execution_contract::ExecutionCode::kUnavailable,
                {},
                std::nullopt,
                execution_contract::ExecutionFact::kNotStarted
            },
            "子任务流派发缺少握手端口"
        };
    }
    dispatch.open = [task, open = std::move(dispatch.open)](TaskRelay::Session& relay
                    ) -> std::variant<TaskStreamContract, TaskReport> {
        if (!task->Begin()) {
            return TaskReport{
                execution_contract::ExecutionFailure{
                    execution_contract::ExecutionCode::kUnavailable,
                    {},
                    std::nullopt,
                    execution_contract::ExecutionFact::kNotStarted
                },
                "子任务转发权已领取或任务已完成"
            };
        }
        return open(relay);
    };
    dispatch.callbacks.complete = [task, complete = std::move(dispatch.callbacks.complete)](TaskReport report) {
        if (complete) {
            complete(report);
        }
        task->Complete(std::move(report));
    };
    dispatch.callbacks.returned = [task, returned = std::move(dispatch.callbacks.returned)] {
        if (returned) {
            returned();
        }
        task->ObserveReturned();
    };
    return dispatch;
}

void TaskControlRpc::ConfirmTaskBinding(
    google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
    task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.ConfirmTaskBinding(controller, request, response, done);
}

void TaskControlRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v10::ExecutionStateReport* request,
    execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto state = request ? protocol::v10::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) ||
        request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void TaskControlRpc::CancelChild(
    google::protobuf::RpcController*, const workflow::v10::CancelChildRequest* request,
    execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId = request && IsValidUuid(request->caller_task_id())
                            ? std::optional<std::string>(request->caller_task_id())
                            : std::nullopt;
    if (!taskId || !IsValidRequestId(request->child_request_id()) || !IsValidUuid(request->requester_instance_id()) ||
        request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelChild(
        *taskId, request->child_request_id(), request->requester_instance_id(), request->caller_plugin_instance_id()
    ));
}
}  // namespace dcp
