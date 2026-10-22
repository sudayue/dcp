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

#include "infra/log/Log.h"
#include "job/JobService.h"
#include "node/NodeService.h"

namespace dcp {
namespace {
using Json = nlohmann::json;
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

GatewayHttpResponse ReplyJobFailure(const JobRecord& record)
{
    const auto& failure = *record.Failure();
    const auto code = failure.execution.code;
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
        {"message", failure.message},
        {"stage", FailureStageName(failure.stage)},
        {"execution_may_continue", record.ExecutionMayContinue()}
    };
    if (failure.stage == JobFailureStage::kStorage) {
        status = 500;
    }
    if (failure.execution.externalCode) {
        error["external_code"] = *failure.execution.externalCode;
    }
    if (!failure.execution.diagnostics.empty()) {
        error["diagnostics"] = failure.execution.diagnostics;
    }
    return InvocationError(record, status, std::move(error));
}

GatewayHttpResponse RootInvocationError(const RootInvocationFailure& failure)
{
    if (failure.code == RootInvocationFailureCode::kExecution && failure.job) {
        return ReplyJobFailure(*failure.job);
    }
    int status = 500;
    std::string_view code = "internal_error";
    switch (failure.code) {
        case RootInvocationFailureCode::kInvalidArgument:
            status = 400;
            code = "invalid_argument";
            break;
        case RootInvocationFailureCode::kNotFound:
            status = 404;
            code = "not_found";
            break;
        case RootInvocationFailureCode::kUnavailable:
            status = 503;
            code = "resource_exhausted";
            break;
        case RootInvocationFailureCode::kEncodingMismatch:
            status = 415;
            code = "unsupported_media_type";
            break;
        case RootInvocationFailureCode::kStorage:
            status = failure.job ? 500 : 503;
            code = "storage_error";
            break;
        case RootInvocationFailureCode::kCancelled:
            status = 503;
            code = "cancelled";
            break;
        case RootInvocationFailureCode::kInternal:
        case RootInvocationFailureCode::kExecution:
            break;
    }
    if (!failure.job) {
        return Error(status, std::string(code), failure.message);
    }
    Json error{
        {"code", code},
        {"message", failure.message},
        {"stage", FailureStageName(failure.stage)},
        {"execution_may_continue", failure.job->ExecutionMayContinue()}
    };
    return InvocationError(*failure.job, status, std::move(error));
}

}  // namespace

HttpGateway::HttpGateway(
    NodeService& nodes, JobService& jobs, HttpGatewayQueries queries, std::chrono::milliseconds timeout
)
    : m_nodeService(nodes)
    , m_jobService(jobs)
    , m_queries(std::move(queries))
    , m_timeout(timeout)
{
    if (timeout.count() <= 0) {
        throw std::invalid_argument("HTTP 调用期限必须为正数");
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
    const auto memory = m_queries.memory ? m_queries.memory() : memory::MemorySnapshot{};

    Json taskMetrics{
        {"root_trees", tasks.rootTrees},
        {"records", tasks.taskRecords},
        {"active_calls", tasks.activeCalls},
        {"awaiting_execution_exit", tasks.awaitingExecutionExit},
        {"unknown_executions", tasks.unknownExecutions},
        {"returned_executions", tasks.returnedExecutions},
        {"cancelling_executions", tasks.cancellingExecutions}
    };
    Json deliveryMetrics{
        {"active_executions", delivery.activeExecutions},
        {"waiting_for_activity", delivery.waitingForActivity},
        {"receiving", delivery.receiving},
        {"authorized", delivery.authorized},
        {"execution_claimed", delivery.executionClaimed},
        {"cancelled", delivery.cancelled},
        {"result_received", delivery.resultReceived},
        {"reported", delivery.reported},
        {"pending_confirmations", delivery.pendingConfirmations}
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
        {"cleanup_failed", storage.cleanupFailures > 0}
    };
    const Json message{
        {"managed_memory",
         {{"limit_bytes", memory.limit},
          {"used_bytes", memory.usedBytes},
          {"peak_bytes", memory.peakBytes},
          {"protected_bytes", memory.protectedBytes},
          {"rejected_requests", memory.rejectedRequests}}},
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
    RootInvocationRequest invocation;
    invocation.inputMemory = std::move(request.inputMemory);
    invocation.pluginId = request.route.pluginId;
    invocation.inputEncoding = *request.inputEncoding;
    invocation.inputData = std::move(request.body);
    invocation.deadline = request.receivedAt + m_timeout;
    invocation.stopRequested = std::move(request.stopRequested);
    invocation.inputTransferred = std::move(request.inputTransferred);
    auto result = m_jobService.InvokeRoot(std::move(invocation));
    if (const auto* failure = std::get_if<RootInvocationFailure>(&result)) {
        return RootInvocationError(*failure);
    }
    auto success = std::get<RootInvocationSuccess>(std::move(result));
    GatewayHttpResponse response;
    // 成功结果已由 JobRegistry 核对冻结输出编码，HTTP 直接投影同一合同。
    response.contentType = ContentType(success.job.expectedOutputEncoding);
    response.invocation = HttpInvocationContext{success.job.jobId, success.job.requestId};
    response.result = std::make_unique<JobResultLease>(std::move(success.result));
    return response;
}
GatewayHttpResponse HttpGateway::ListPlugins(const std::string& pluginId)
{
    std::map<std::string, Json> plugins;
    for (const auto& descriptor : m_nodeService.ListPluginPublications()) {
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
            return item["version"] == descriptor.release.version;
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
                 {"operations", std::move(operations)},
                 {"capacity_profiles", Json::array()}}
            );
            release = std::prev(releases.end());
        }
        const auto& limits = descriptor.publishedLimits;
        (*release)["capacity_profiles"].push_back(
            {{"max_running", limits.maxActiveExecutions},
             {"max_queued", limits.maxQueuedTasks},
             {"max_queued_size", limits.maxQueuedInputBytes},
             {"max_input_size", limits.maxInputBytes},
             {"max_result_size", limits.maxResultBytes}}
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
