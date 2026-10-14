#include "HttpGateway.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "job/JobService.h"
#include "node/NodeService.h"

namespace dcp {
namespace {
using Json = nlohmann::json;
using execution_contract::ExecutionCall;
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;

std::string Dump(const Json& value)
{
    return value.dump(-1, ' ', false, Json::error_handler_t::replace);
}
GatewayHttpResponse Reply(int status, const Json& body)
{
    GatewayHttpResponse response;
    response.status = status;
    response.body = Dump(body);
    return response;
}
GatewayHttpResponse Error(int status, const std::string& code, const std::string& message)
{
    return Reply(status, {{"error", {{"code", code}, {"message", message}}}});
}
std::string_view EncodingName(PayloadEncoding encoding)
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return "json";
        case PayloadEncoding::kProtobuf:
            return "protobuf";
        case PayloadEncoding::kBinary:
            return "binary";
        case PayloadEncoding::kUnspecified:
            return "unspecified";
    }
    return "unknown";
}
std::string_view ContentType(PayloadEncoding encoding)
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return "application/json";
        case PayloadEncoding::kProtobuf:
            return "application/x-protobuf";
        case PayloadEncoding::kBinary:
            return "application/octet-stream";
        case PayloadEncoding::kUnspecified:
            break;
    }
    throw std::logic_error("结果编码未指定或未知");
}
std::string_view CodeName(ExecutionCode code)
{
    switch (code) {
        case ExecutionCode::kSucceeded:
            return "succeeded";
        case ExecutionCode::kInvalidArgument:
            return "invalid_argument";
        case ExecutionCode::kNotFound:
            return "not_found";
        case ExecutionCode::kUnavailable:
            return "unavailable";
        case ExecutionCode::kExecutionFailed:
            return "execution_failed";
        case ExecutionCode::kTimeout:
            return "timeout";
        case ExecutionCode::kTransportFailure:
            return "transport_failure";
        case ExecutionCode::kInstanceMismatch:
            return "instance_mismatch";
        case ExecutionCode::kInternal:
            return "internal_error";
        case ExecutionCode::kCancelled:
            return "cancelled";
        case ExecutionCode::kStopping:
            return "stopping";
        case ExecutionCode::kNotDispatched:
            return "not_dispatched";
    }
    return "internal_error";
}
std::string_view FailureStageName(JobFailureStage stage)
{
    switch (stage) {
        case JobFailureStage::kNone:
            return "none";
        case JobFailureStage::kExecution:
            return "execution";
        case JobFailureStage::kDeadline:
            return "deadline";
        case JobFailureStage::kStorage:
            return "storage";
        case JobFailureStage::kShutdown:
            return "shutdown";
        case JobFailureStage::kCancellation:
            return "cancellation";
    }
    return "execution";
}
GatewayHttpResponse InvocationError(const JobRecord& record, int status, Json error)
{
    return Reply(status, {{"job_id", record.jobId}, {"request_id", record.requestId}, {"error", error}});
}

GatewayHttpResponse JobFailure(const JobRecord& record)
{
    const auto code = record.executionCode.value_or(ExecutionCode::kInternal);
    int status = 500;
    switch (code) {
        case ExecutionCode::kInvalidArgument:
            status = 400;
            break;
        case ExecutionCode::kNotFound:
            status = 404;
            break;
        case ExecutionCode::kUnavailable:
        case ExecutionCode::kCancelled:
        case ExecutionCode::kStopping:
        case ExecutionCode::kNotDispatched:
            status = 503;
            break;
        case ExecutionCode::kTimeout:
            status = 504;
            break;
        case ExecutionCode::kExecutionFailed:
        case ExecutionCode::kTransportFailure:
        case ExecutionCode::kInstanceMismatch:
            status = 502;
            break;
        case ExecutionCode::kSucceeded:
        case ExecutionCode::kInternal:
            break;
    }
    Json error{
        {"code", CodeName(code)},
        {"message", record.errorMessage},
        {"stage", FailureStageName(record.failureStage)},
        {"execution_may_continue", record.executionMayContinue}
    };
    if (record.failureStage == JobFailureStage::kStorage) {
        status = 500;
    }
    if (record.externalCode) {
        error["external_code"] = *record.externalCode;
    }
    if (!record.diagnostics.empty()) {
        error["diagnostics"] = record.diagnostics;
    }
    return InvocationError(record, status, std::move(error));
}

}  // namespace

HttpGateway::HttpGateway(
    NodeService& nodes, JobService& jobs, HttpGatewayQueries queries, std::chrono::milliseconds timeout,
    std::size_t maxResultSize
)
    : m_nodeService(nodes)
    , m_jobService(jobs)
    , m_queries(std::move(queries))
    , m_timeout(timeout)
    , m_maxResultSize(maxResultSize)
{
    if (timeout.count() <= 0 || maxResultSize == 0) {
        throw std::invalid_argument("HTTP 调用期限和结果上限必须为正数");
    }
}
GatewayHttpResponse HttpGateway::Handle(GatewayHttpRequest request)
{
    try {
        const auto& route = request.route;
        switch (route.action) {
            case HttpAction::kMetrics:
                return GetMetrics();
            case HttpAction::kListPlugins:
                return ListPlugins({});
            case HttpAction::kDescribePlugin:
                return ListPlugins(route.pluginId);
            case HttpAction::kInvokePlugin:
                return InvokePlugin(request);
            case HttpAction::kProbe:
                // 探针由 HttpServer 消费正式 ready 状态，不经过 Gateway。
                break;
        }
        return Error(404, "not_found", "接口路径不存在");
    } catch (const std::exception& error) {
        ERRLOG("HTTP v4 适配异常：%s", error.what());
        return Error(500, "internal_error", "HTTP 请求处理失败");
    } catch (...) {
        return Error(500, "internal_error", "HTTP 请求处理发生未知异常");
    }
}
GatewayHttpResponse HttpGateway::GetMetrics()
{
    const auto storage = m_queries.results ? m_queries.results() : JobResultStoreSnapshot{};
    const auto tasks = m_queries.tasks ? m_queries.tasks() : TaskCoordinatorSnapshot{};
    const auto payload = m_queries.payload ? m_queries.payload() : PlatformPayloadStatistics{};
    const auto delivery = m_queries.delivery ? m_queries.delivery() : NodeTaskDeliverySnapshot{};

    Json taskMetrics{
        {"root_trees", tasks.rootTrees},
        {"records", tasks.taskRecords},
        {"active_calls", tasks.activeCalls},
        {"compute_invocations", tasks.computeInvocations},
        {"awaiting_execution_exit", tasks.awaitingExecutionExit},
        {"unknown_executions", tasks.unknownExecutions},
        {"returned_executions", tasks.returnedExecutions},
        {"cancelling_executions", tasks.cancellingExecutions}
    };
    Json deliveryMetrics{
        {"queued", delivery.queued},
        {"offered", delivery.offered},
        {"receiving", delivery.receiving},
        {"authorized", delivery.authorized},
        {"execution_claimed", delivery.executionClaimed},
        {"cancelled", delivery.cancelled},
        {"result_received", delivery.resultReceived},
        {"reported", delivery.reported},
        {"pending_confirmations", delivery.pendingConfirmations},
        {"waiting_fetch", delivery.waitingFetch}
    };
    Json payloadMetrics{
        {"cached_size", payload.cachedSize},
        {"reserved_size", payload.reservedSize},
        {"registered_files", payload.registeredFiles},
        {"active_reads", payload.activeReads}
    };
    Json projectionMetrics{
        {"available", m_queries.projectionAvailable && m_queries.projectionAvailable()},
        {"converged", m_queries.projectionConverged && m_queries.projectionConverged()}
    };
    Json resultStoreMetrics{
        {"used_size", storage.usedSize},
        {"reserved_size", storage.reservedSize},
        {"entries", storage.entries},
        {"active_downloads", storage.activeReaders},
        {"cleanup_failures", storage.cleanupFailures},
        {"download_failures", storage.readFailures},
        {"cleanup_failed", storage.cleanupFailed}
    };
    const Json message{
        {"tasks", std::move(taskMetrics)},
        {"delivery", std::move(deliveryMetrics)},
        {"payload", std::move(payloadMetrics)},
        {"worker_projection", std::move(projectionMetrics)},
        {"result_store", std::move(resultStoreMetrics)}
    };
    return Reply(200, message);
}
GatewayHttpResponse HttpGateway::InvokePlugin(GatewayHttpRequest& request)
{
    if (!request.inputEncoding) {
        return Error(400, "invalid_argument", "提交缺少输入编码");
    }
    const auto& pluginId = request.route.pluginId;
    ExecutionCall invocation;
    invocation.frozenReleases = m_nodeService.FreezeReleases();
    const auto release = invocation.frozenReleases->find(pluginId);
    if (release == invocation.frozenReleases->end()) {
        return Error(404, "not_found", "没有该插件的在线发布");
    }
    invocation.target = release->second;
    const auto calculation = m_nodeService.PublicCalculation(invocation.target);
    if (!calculation) {
        return Error(400, "invalid_argument", "最高在线发布没有唯一的公开计算入口");
    }
    invocation.request.operation = calculation->name;
    const PluginSelection selection{invocation.target, calculation->name};
    const auto admission = m_nodeService.CheckAdmission(selection, request.body.size(), 1);
    const auto* selected = std::get_if<PluginOperation>(&admission);
    if (!selected) {
        if (std::get<NodeAdmissionFailure>(admission) == NodeAdmissionFailure::kContractNotFound) {
            return Error(404, "not_found", "最高在线发布没有请求的操作");
        }
        return Error(503, "resource_exhausted", "最高在线发布的操作未启用或不支持输入容量");
    }
    if (selected->visibility != PluginOperationVisibility::kPublic) {
        return Error(404, "not_found", "根入口只允许公开操作");
    }
    const auto encoding = *request.inputEncoding;
    if (selected->inputEncoding != encoding) {
        return Error(415, "unsupported_media_type", "Content-Type 与操作输入编码不匹配");
    }
    invocation.maxResultSize = m_nodeService.PublicResultBudget(selection, request.body.size(), m_maxResultSize);
    if (invocation.maxResultSize == 0) {
        return Error(503, "resource_exhausted", "没有支持本次输入的结果容量");
    }
    invocation.remainingTimeout = static_cast<std::uint64_t>(m_timeout.count());
    invocation.request.requestId = GenerateUuidV4();
    invocation.request.inputEncoding = encoding;
    invocation.request.inputData = std::move(request.body);
    return ExecuteInvocation(std::move(invocation), request);
}

GatewayHttpResponse HttpGateway::ExecuteInvocation(ExecutionCall invocation, GatewayHttpRequest& request)
{
    if (request.stopRequested && request.stopRequested()) {
        return Error(503, "cancelled", "HTTP 请求已断连或正在停止，未接纳计算");
    }
    const auto deadline = request.receivedAt + std::chrono::milliseconds(invocation.remainingTimeout);
    const auto started = m_jobService.StartJob(std::move(invocation), deadline);
    // StartJob 已接管正文或销毁接纳失败的输入；同步等待只占入口许可，不再重复预留正文。
    if (request.inputTransferred) {
        request.inputTransferred();
    }
    if (started.code != JobStartCode::kOk) {
        switch (started.code) {
            case JobStartCode::kInvalidArgument:
                return Error(400, "invalid_argument", started.message);
            case JobStartCode::kNotFound:
                return Error(404, "not_found", started.message);
            case JobStartCode::kUnavailable:
                return Error(503, "resource_exhausted", started.message);
            case JobStartCode::kStorageError:
                return Error(503, "storage_error", started.message);
            case JobStartCode::kInternalError:
                return Error(500, "internal_error", started.message);
            case JobStartCode::kOk:
                break;
        }
    }
    try {
        auto waited = m_jobService.WaitForCompletion(started.jobId, deadline, request.stopRequested);
        if (const auto* failure = std::get_if<JobWaitFailure>(&waited)) {
            const auto reason =
                failure->code == JobWaitCode::kTimedOut ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
            const auto cancelled = m_jobService.CancelJob(started.jobId, reason);
            if (cancelled) {
                if (cancelled->state == JobState::kSucceeded) {
                    if (reason == ExecutionCode::kTimeout) {
                        return ReadResult(*cancelled);
                    }
                    return InvocationError(
                        *cancelled, 503,
                        {{"code", "cancelled"},
                         {"message", "HTTP 同步等待已断连或正在停止"},
                         {"stage", "cancellation"},
                         {"execution_may_continue", false}}
                    );
                }
                return JobFailure(*cancelled);
            }
            return Error(500, "internal_error", failure->message);
        }
        const auto& record = std::get<JobRecord>(waited);
        if (record.state != JobState::kSucceeded) {
            return JobFailure(record);
        }
        return ReadResult(record);
    } catch (...) {
        // HTTP 处理失败也撤销整树；逻辑取消不授权提前释放实际执行资源。
        const auto cancelled = m_jobService.CancelJob(started.jobId);
        if (cancelled) {
            return InvocationError(
                *cancelled, 500,
                {{"code", "internal_error"},
                 {"message", "HTTP 同步调用处理失败"},
                 {"stage", "shutdown"},
                 {"execution_may_continue", cancelled->executionMayContinue}}
            );
        }
        throw;
    }
}

GatewayHttpResponse HttpGateway::ReadResult(const JobRecord& record)
{
    auto read = m_jobService.GetResult(record.jobId);
    if (const auto* failure = std::get_if<JobResultFailure>(&read)) {
        const bool unavailable = failure->code == JobResultCode::kUnavailable;
        return InvocationError(
            record, unavailable ? 503 : 500,
            {{"code", unavailable ? "resource_exhausted" : "storage_error"},
             {"message", failure->message},
             {"stage", "storage"},
             {"execution_may_continue", false}}
        );
    }
    if (!record.result) {
        return InvocationError(
            record, 500,
            {{"code", "storage_error"},
             {"message", "成功 Job 缺少结果元数据"},
             {"stage", "storage"},
             {"execution_may_continue", false}}
        );
    }
    const auto& result = *record.result;
    GatewayHttpResponse response;
    response.contentType = ContentType(result.encoding);
    response.invocation = HttpInvocationContext{record.jobId, record.requestId};
    response.result = std::make_unique<JobResultLease>(std::get<JobResultLease>(std::move(read)));
    return response;
}
GatewayHttpResponse HttpGateway::ListPlugins(const std::string& pluginId)
{
    std::map<std::string, Json> plugins;
    for (const auto& descriptor : m_nodeService.ListPublicPluginPublications()) {
        if (!pluginId.empty() && pluginId != descriptor.release.pluginId) {
            continue;
        }
        auto [found, inserted] = plugins.emplace(
            descriptor.release.pluginId,
            Json{
                {"plugin_id", descriptor.release.pluginId},
                {"display_name", descriptor.displayName},
                {"releases", Json::array()}
            }
        );
        (void)inserted;
        auto& releases = found->second["releases"];
        auto release = std::find_if(releases.begin(), releases.end(), [&](const Json& item) {
            return item["version"] == descriptor.release.version &&
                   item["package_digest"] == descriptor.release.packageDigest;
        });
        if (release == releases.end()) {
            Json operations = Json::array();
            for (const auto& operation : descriptor.operations) {
                operations.push_back(
                    {{"name", operation.name},
                     {"input_encoding", EncodingName(operation.inputEncoding)},
                     {"output_encoding", EncodingName(operation.outputEncoding)}}
                );
            }
            releases.push_back(
                {{"version", descriptor.release.version},
                 {"package_digest", descriptor.release.packageDigest},
                 {"operations", std::move(operations)},
                 {"capacity_profiles", Json::array()}}
            );
            release = std::prev(releases.end());
        }
        const auto& limits = descriptor.limits;
        (*release)["capacity_profiles"].push_back(
            {{"max_running", limits.maxRunning},
             {"max_queued", limits.maxQueued},
             {"max_queued_size", limits.maxQueuedSize},
             {"max_input_size", limits.maxInputSize},
             {"max_result_size", limits.maxResultSize}}
        );
    }
    if (!pluginId.empty()) {
        const auto found = plugins.find(pluginId);
        return found == plugins.end() ? Error(404, "not_found", "没有该插件的在线发布") : Reply(200, found->second);
    }
    Json rows = Json::array();
    for (auto& [id, descriptor] : plugins) {
        (void)id;
        rows.push_back(std::move(descriptor));
    }
    return Reply(200, {{"plugins", std::move(rows)}});
}
}  // namespace dcp
