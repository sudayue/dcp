/** @file PluginRuntimeRpc.cpp
 * @brief v4 实例校验、调用预算转换与完成责任。
 */
#include "PluginRuntimeRpc.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "plugin/Runtime/PluginRuntime.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

/** @brief 完成回调持有响应借用和必要元数据，回包之后不再访问框架拥有的对象。 */
struct Reply
{
    google::protobuf::RpcController* controller;
    execution::v4::ExecuteResponse* response;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selected;
    PayloadSchema outputSchema;
    std::string instanceId;

    ~Reply() { brpc::ClosureGuard guard(done); }

    void Complete(ExecutionOutcome result)
    {
        brpc::ClosureGuard guard(std::exchange(done, nullptr));
        try {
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
    protocol::v4::WriteOutcome(
        request ? request->request_id() : "", {}, {}, {}, ExecutionOutcome::Failed(code, std::move(message)), response
    );
}

}  // namespace

PluginRuntimeRpc::PluginRuntimeRpc(
    PluginRuntime& runtime, PluginDescriptor descriptor, std::string instanceName,
    std::optional<PluginInstancePolicy> policy
)
    : m_runtime(runtime)
    , m_instanceName(std::move(instanceName))
    , m_advertisement(MakePluginAdvertisement(std::move(descriptor), policy))
{
    if (const auto error = ValidatePluginAdvertisement(m_advertisement)) {
        throw std::invalid_argument(*error);
    }
    for (const auto& capability : m_advertisement.enabledOperations) {
        const auto* declaredOperation = FindPluginOperation(m_advertisement.definition, capability.operation);
        const auto& operation = *declaredOperation;
        if (operation.kind != PluginOperationKind::kCompute ||
            operation.visibility != PluginOperationVisibility::kPublic) {
            throw std::invalid_argument("当前 Compute 宿主只接纳公开 Compute，混合 Workflow 宿主接线尚未完成");
        }
    }
    if (!IsValidUuid(m_runtime.InstanceId()) || m_instanceName.empty() || m_instanceName.size() > 128 ||
        m_instanceName.find('\0') != std::string::npos) {
        throw std::invalid_argument("插件进程实例身份或展示名非法");
    }
    const auto& limits = m_runtime.Limits();
    const auto& declared = m_advertisement.definition.limits;
    if (limits.maxRunning > declared.maxRunning || limits.maxQueued > declared.maxQueued ||
        limits.maxQueuedBytes > declared.maxQueuedBytes || limits.maxPayloadBytes > declared.maxInputBytes ||
        limits.maxResultBytes > declared.maxResultBytes ||
        m_advertisement.maxLiveSessions > limits.maxRunning + limits.maxQueued ||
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

void PluginRuntimeRpc::Probe(
    google::protobuf::RpcController* controller, const v4::ProbeRequest* request, v4::ProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (!request || request->protocol_version() != protocol::v4::kExecutionProtocolVersion ||
        m_runtime.State() != PluginRuntimeState::kRunning) {
        if (controller) {
            controller->SetFailed("插件 Probe 协议不兼容或 Runtime 不可用");
        }
        return;
    }
    response->Clear();
    protocol::v4::WriteAdvertisement(m_advertisement, response->mutable_plugin());
    response->set_instance_id(m_runtime.InstanceId());
    response->set_instance_name(m_instanceName);
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    const auto snapshot = m_runtime.Snapshot();
    response->set_running(snapshot.running);
    response->set_queued(snapshot.queued);
    response->set_queued_bytes(snapshot.queuedBytes);
    response->set_rejected_inputs(snapshot.rejectedInputs);
    response->set_rejected_results(snapshot.rejectedResults);
    response->set_timed_out_running(snapshot.timedOutRunning);
    response->set_recent_error(snapshot.recentError);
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
    try {
        std::string error;
        auto invocation =
            protocol::v4::ReadInvocation(*request, m_advertisement.definition.limits.maxInputBytes, error);
        if (!invocation) {
            Reject(request, response, ExecutionCode::kInvalidArgument, std::move(error));
            return;
        }
        if (request->expected_instance_id() != m_runtime.InstanceId()) {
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
                m_advertisement, selected, invocation->request.input.data.size(), invocation->maxResultBytes
            )) {
            Reject(request, response, ExecutionCode::kUnavailable, "操作未启用或超过本实例实际字节预算");
            return;
        }
        PluginExecutionBudget budget;
        budget.deadline = receivedAt + std::chrono::milliseconds(invocation->remainingTimeoutMs);
        budget.maxResultBytes = invocation->maxResultBytes;
        reply = std::make_shared<Reply>();
        reply->controller = controller;
        reply->response = response;
        reply->requestId = invocation->request.requestId;
        reply->selected = selected;
        reply->outputSchema = operation->output;
        reply->instanceId = m_runtime.InstanceId();
        reply->done = guard.release();
        m_runtime.CalculateAsync(std::move(invocation->request), budget, [reply](ExecutionOutcome result) {
            reply->Complete(std::move(result));
        });
    } catch (const std::exception& error) {
        auto failure =
            ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
        if (reply) {
            reply->Complete(std::move(failure));
        } else {
            Reject(request, response, failure.Code(), failure.Message());
        }
    } catch (...) {
        if (reply) {
            reply->Complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "插件执行边界发生未知异常"));
        } else {
            Reject(request, response, ExecutionCode::kInternal, "插件执行边界发生未知异常");
        }
    }
}

}  // namespace dcp::plugin
