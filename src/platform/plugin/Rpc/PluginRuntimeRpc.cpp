/** @file PluginRuntimeRpc.cpp
 * @brief v4 实例校验、调用预算转换与完成责任。
 */
#include "PluginRuntimeRpc.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "plugin/Runtime/ExecutionTracker.h"
#include "plugin/Runtime/PluginRuntime.h"
#include "plugin/Runtime/RuntimeAdmission.h"
#include "plugin/Runtime/WorkflowRuntime.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

/** @brief 完成回调持有响应借用和必要元数据，回包之后不再访问框架拥有的对象。 */
struct Reply
{
    std::shared_ptr<ExecutionExitLease> executionLease;
    std::shared_ptr<RuntimeAdmissionLease> wireInputLease;
    std::shared_ptr<data::ProducerDataStore> dataStore;
    std::string nodeInstanceId;
    std::optional<execution_contract::TaskScope> origin;
    std::chrono::steady_clock::time_point deadline;
    google::protobuf::RpcController* controller;
    execution::v4::ExecuteResponse* response;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selected;
    PayloadSchema outputSchema;
    std::string instanceId;
    std::mutex mutex;
    bool completed = false;

    ~Reply() { brpc::ClosureGuard guard(done); }

    void Complete(ExecutionOutcome result)
    {
        google::protobuf::Closure* completion;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completed) {
                return;
            }
            completed = true;
            completion = std::exchange(done, nullptr);
        }
        brpc::ClosureGuard guard(completion);
        try {
            if (dataStore && result.IsSucceeded()) {
                const auto message = result.Message();
                const auto receipt = result.Receipt();
                auto payload = std::move(result).TakeResult();
                payload.schemaId = outputSchema.id;
                payload.schemaVersion = outputSchema.version;
                payload.encoding = outputSchema.encoding;
                if (auto failure = dataStore->Externalize(payload, nodeInstanceId, deadline, executionLease, origin)) {
                    result =
                        ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "输出数据发布失败：" + failure->message);
                } else {
                    result = ExecutionOutcome::Succeeded(std::move(payload), message, receipt);
                }
                if (origin && executionLease && executionLease->StopRequested()) {
                    dataStore->CancelScope(*origin);
                }
            }
            protocol::v4::WriteOutcome(requestId, selected, outputSchema, instanceId, std::move(result), response);
        } catch (...) {
            if (controller) {
                controller->SetFailed("无法写入插件执行响应");
            }
        }
    }
};

void Reject(
    const execution::v4::ExecuteRequest* request, execution::v4::ExecuteResponse* response, ExecutionCode code,
    std::string message
)
{
    auto failure = ExecutionOutcome::Failed(code, std::move(message));
    failure.ConfirmNotStarted();
    protocol::v4::WriteOutcome(request ? request->request_id() : "", {}, {}, {}, std::move(failure), response);
}

}  // namespace

PluginRuntimeRpc::PluginRuntimeRpc(
    PluginRuntime& runtime, PluginDescriptor descriptor, std::string instanceName,
    std::optional<PluginInstancePolicy> policy
)
    : PluginRuntimeRpc(
          &runtime, nullptr, descriptor, runtime.InstanceId(), std::move(instanceName),
          policy.value_or(PluginInstancePolicy{
              MakePluginAdvertisement(descriptor).enabledOperations,
              runtime.Limits().maxRunning + runtime.Limits().maxQueued
          })
      )
{
}

PluginRuntimeRpc::PluginRuntimeRpc(
    PluginRuntime* compute, WorkflowRuntime* workflow, PluginDescriptor descriptor, std::string instanceId,
    std::string instanceName, PluginInstancePolicy policy, execution_contract::TaskExecutionAuthorizer authorize,
    std::shared_ptr<ExecutionTracker> executions, std::shared_ptr<data::ProducerDataStore> dataStore,
    std::shared_ptr<data::DataClient> dataClient, std::shared_ptr<RuntimeAdmission> admission
)
    : m_runtime(compute)
    , m_workflow(workflow)
    , m_instanceId(std::move(instanceId))
    , m_instanceName(std::move(instanceName))
    , m_advertisement(MakePluginAdvertisement(std::move(descriptor), policy))
    , m_authorize(std::move(authorize))
    , m_executions(executions ? std::move(executions) : std::make_shared<ExecutionTracker>())
    , m_dataStore(std::move(dataStore))
    , m_dataClient(std::move(dataClient))
    , m_admission(std::move(admission))
{
    if (const auto error = ValidatePluginAdvertisement(m_advertisement)) {
        throw std::invalid_argument(*error);
    }
    for (const auto& capability : m_advertisement.enabledOperations) {
        const auto* declaredOperation = FindPluginOperation(m_advertisement.definition, capability.operation);
        const auto& operation = *declaredOperation;
        if ((operation.kind == PluginOperationKind::kCompute && !m_runtime) ||
            (operation.kind == PluginOperationKind::kWorkflow && !m_workflow)) {
            throw std::invalid_argument("已启用操作缺少对应执行器");
        }
    }
    if (!IsValidUuid(m_instanceId) || m_instanceName.empty() || m_instanceName.size() > 128 ||
        m_instanceName.find('\0') != std::string::npos) {
        throw std::invalid_argument("插件进程实例身份或展示名非法");
    }
    if (!m_runtime) {
        return;
    }
    if (m_runtime->InstanceId() != m_instanceId) {
        throw std::invalid_argument("Compute 与混合宿主实例身份不符");
    }
    const auto& limits = m_runtime->Limits();
    const auto& declared = m_advertisement.definition.limits;
    if (limits.maxRunning > declared.maxRunning || limits.maxQueued > declared.maxQueued ||
        limits.maxQueuedBytes > declared.maxQueuedBytes || limits.maxPayloadBytes > declared.maxInputBytes ||
        limits.maxResultBytes > declared.maxResultBytes ||
        (!m_workflow && m_advertisement.maxLiveSessions > limits.maxRunning + limits.maxQueued) ||
        std::any_of(
            m_advertisement.enabledOperations.begin(), m_advertisement.enabledOperations.end(),
            [&](const auto& capability) {
                return capability.maxInputBytes > limits.maxPayloadBytes ||
                       capability.maxResultBytes > limits.maxResultBytes;
            }
        )) {
        throw std::invalid_argument("插件注册描述与 Runtime 实际容量不一致");
    }
}

void PluginRuntimeRpc::ConfigureObservation(PluginRuntimeObservation observation)
{
    if (m_observation) {
        throw std::logic_error("插件观测端口只能在监听启动前装配一次");
    }
    m_observation = std::move(observation);
}
void PluginRuntimeRpc::Probe(
    google::protobuf::RpcController* controller, const v4::ProbeRequest* request, v4::ProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (!request || request->protocol_version() != protocol::v4::kExecutionProtocolVersion) {
        if (controller) {
            controller->SetFailed("插件 Probe 协议不兼容或 Runtime 不可用");
        }
        return;
    }
    response->Clear();
    protocol::v4::WriteAdvertisement(m_advertisement, response->mutable_plugin());
    response->set_instance_id(m_instanceId);
    response->set_instance_name(m_instanceName);
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    const auto snapshot =
        m_runtime ? m_runtime->Snapshot() : PluginRuntimeSnapshot{PluginRuntimeState::kRunning, 0, 0, 0, 0, 0, 0, {}};
    response->set_running(snapshot.running);
    response->set_queued(snapshot.queued);
    response->set_queued_bytes(snapshot.queuedBytes);
    response->set_rejected_inputs(snapshot.rejectedInputs);
    response->set_rejected_results(snapshot.rejectedResults);
    response->set_timed_out_running(snapshot.timedOutRunning);
    response->set_recent_error(snapshot.recentError);
    const auto workflow = m_workflow ? m_workflow->Snapshot() : WorkflowRuntimeSnapshot{};
    const auto admission = m_admission ? m_admission->Snapshot() : RuntimeAdmissionSnapshot{};
    response->set_stopping(
        (m_runtime && snapshot.state != PluginRuntimeState::kRunning) || workflow.stopping || admission.stopping
    );
    response->set_activity(
        m_observation && m_observation->activity ? m_observation->activity->Active() : snapshot.running
    );
    response->set_live_sessions(
        m_admission ? admission.sessions : snapshot.running + snapshot.queued + workflow.liveSessions
    );
    response->set_retained_input_bytes(m_admission ? admission.inputBytes : snapshot.queuedBytes + workflow.inputBytes);
    response->set_waiting(workflow.waiting);
    response->set_resume_queued(workflow.resumeQueued);
    if (m_observation) {
        response->set_outbound_rpc_tails(m_observation->outboundRpcTails ? m_observation->outboundRpcTails() : 0);
        response->set_data_server_transfers(
            m_observation->dataServerTransfers ? m_observation->dataServerTransfers() : 0
        );
    }
    if (m_dataStore) {
        const auto data = m_dataStore->Snapshot();
        response->set_data_stored_bytes(data.storage.usedBytes);
        response->set_data_objects(data.objects);
        response->set_data_leases(data.leases);
    }
    if (m_dataClient) {
        response->set_data_client_transfers(m_dataClient->Snapshot().activeTransfers);
    }
    if (m_executions) {
        const auto executions = m_executions->Snapshot();
        response->set_execution_accepted(executions.accepted);
        response->set_execution_returned(executions.returned);
        response->set_execution_drained(executions.drained);
        response->set_unknown_execution_exits(executions.unknownExits);
    }
}

void PluginRuntimeRpc::Execute(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    execution::v4::ExecuteResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    const auto receivedAt = std::chrono::steady_clock::now();
    if (!request) {
        Reject(request, response, ExecutionCode::kInvalidArgument, "插件执行请求为空");
        return;
    }
    std::shared_ptr<Reply> reply;
    bool ownsCompletion = false;
    try {
        std::string error;
        auto invocation =
            protocol::v4::ReadInvocation(*request, m_advertisement.definition.limits.maxInputBytes, error);
        if (!invocation) {
            Reject(request, response, ExecutionCode::kInvalidArgument, std::move(error));
            return;
        }
        if (request->expected_instance_id() != m_instanceId) {
            Reject(request, response, ExecutionCode::kInstanceMismatch, "Plugin 执行实例失配");
            return;
        }
        const auto& target = invocation->target;
        if (target.pluginId != m_advertisement.definition.pluginId ||
            target.version != m_advertisement.definition.version ||
            target.packageDigest != m_advertisement.definition.packageDigest) {
            Reject(request, response, ExecutionCode::kNotFound, "固定实现或发布与当前插件不一致");
            return;
        }
        const auto selected = execution_contract::MakePluginSelection(*invocation);
        const auto* operation = FindPluginOperation(m_advertisement.definition, selected.operation);
        if (!operation || !(operation->input == selected.input)) {
            Reject(request, response, ExecutionCode::kInvalidArgument, "操作或输入 schema 与登记合同不一致");
            return;
        }
        if (!MatchesPluginAdvertisement(
                m_advertisement, selected, invocation->request.input.ByteSize(), invocation->maxResultBytes
            )) {
            Reject(request, response, ExecutionCode::kUnavailable, "操作未启用或超过本实例实际字节预算");
            return;
        }
        const auto& scope = invocation->request.scope;
        if ((operation->kind == PluginOperationKind::kWorkflow ||
             operation->visibility == PluginOperationVisibility::kInternal) &&
            !scope) {
            Reject(request, response, ExecutionCode::kInvalidArgument, "Workflow 和内部操作缺少控制授权 scope");
            return;
        }
        if (scope && (scope->pluginInstanceId != m_instanceId || scope->kind != operation->kind)) {
            Reject(request, response, ExecutionCode::kInstanceMismatch, "插件执行 scope 的身份或类别不符");
            return;
        }
        if (scope) {
            if (!m_authorize) {
                Reject(request, response, ExecutionCode::kInvalidArgument, "插件宿主未装配本机执行确认");
                return;
            }
            if (auto failure = m_authorize(*invocation)) {
                Reject(request, response, failure->Code(), failure->Message());
                return;
            }
        }
        PluginExecutionBudget budget;
        budget.deadline = receivedAt + std::chrono::milliseconds(invocation->remainingTimeoutMs);
        budget.maxResultBytes = invocation->maxResultBytes;
        if (scope) {
            budget.executionLease = m_executions->Admit(*scope);
            if (!budget.executionLease) {
                Reject(request, response, ExecutionCode::kNotDispatched, "执行记录容量不足或scope重复");
                return;
            }
            budget.stopRequested = [lease = budget.executionLease] { return lease->StopRequested(); };
        }
        reply = std::make_shared<Reply>();
        reply->executionLease = budget.executionLease;
        if (scope && m_dataStore) {
            reply->dataStore = m_dataStore;
            reply->nodeInstanceId = scope->nodeInstanceId;
            reply->deadline = budget.deadline;
            reply->origin = scope;
        }
        if (m_admission) {
            // RPC拥有原inline消息，业务拥有独立副本；两份真实字节分别预留。
            reply->wireInputLease = m_admission->AcquireInputs(request->input().data().size());
            budget.preparedInputLease = m_admission->AcquireInputs(invocation->request.input.ByteSize());
            if (!reply->wireInputLease || !budget.preparedInputLease) {
                Reject(request, response, ExecutionCode::kUnavailable, "插件输入真实副本容量不足");
                return;
            }
        }
        if (!invocation->request.input.IsInline()) {
            if (!scope || !m_dataClient || !budget.preparedInputLease) {
                Reject(request, response, ExecutionCode::kUnavailable, "插件未装配DataRef直取或拥有数据预留");
                return;
            }
            auto materialized = m_dataClient->Materialize(
                std::move(invocation->request.input), scope->nodeInstanceId, budget.deadline, budget.stopRequested
            );
            if (auto* failure = std::get_if<data::DataFailure>(&materialized)) {
                Reject(
                    request, response, ExecutionCode::kExecutionFailed, "输入数据校验/获取失败：" + failure->message
                );
                return;
            }
            invocation->request.input = std::get<execution_contract::ExecutionPayload>(std::move(materialized));
        }
        reply->controller = controller;
        reply->response = response;
        reply->requestId = invocation->request.requestId;
        reply->selected = selected;
        reply->outputSchema = operation->output;
        reply->instanceId = m_instanceId;
        reply->done = guard.release();
        ownsCompletion = true;
        auto completion = [reply, lease = budget.executionLease](ExecutionOutcome result) {
            if (lease) {
                lease->Complete(result.Code());
            }
            reply->Complete(std::move(result));
        };
        if (operation->kind == PluginOperationKind::kWorkflow) {
            m_workflow->CalculateAsync(std::move(invocation->request), std::move(budget), std::move(completion));
        } else {
            m_runtime->CalculateAsync(std::move(invocation->request), std::move(budget), std::move(completion));
        }
    } catch (const std::exception& error) {
        auto failure =
            ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
        if (ownsCompletion) {
            reply->Complete(std::move(failure));
        } else {
            Reject(request, response, failure.Code(), failure.Message());
        }
    } catch (...) {
        if (ownsCompletion) {
            reply->Complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "插件执行边界发生未知异常"));
        } else {
            Reject(request, response, ExecutionCode::kInternal, "插件执行边界发生未知异常");
        }
    }
}

void PluginRuntimeRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v4::ExecutionControlRequest* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->scope()) : std::nullopt;
    const auto reason = request ? protocol::v4::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!scope || !reason || request->protocol_version() != 4 || request->expected_instance_id() != m_instanceId) {
        return;
    }
    const bool accepted = m_executions->Cancel(*scope, *reason);
    response->set_accepted(accepted);
    if (accepted && m_dataStore) {
        m_dataStore->CancelScope(*scope);
    }
    if (accepted && m_runtime && scope->kind == PluginOperationKind::kCompute) {
        m_runtime->Cancel(*scope, *reason);
    }
}

void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v4::ExecutionControlRequest* request,
    execution::v4::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->scope()) : std::nullopt;
    if (!scope || request->protocol_version() != 4 || request->expected_instance_id() != m_instanceId) {
        return;
    }
    const auto state = m_executions->Find(*scope);
    response->set_known(state.has_value());
    if (state) {
        protocol::v4::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
