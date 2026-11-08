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

#include "HttpError.h"
#include "infra/log/Log.h"
#include "job/JobService.h"
#include "node/NodeService.h"

namespace dcp {
namespace {
using Json = nlohmann::json;
using execution_contract::ExecutionCode;
using execution_contract::PayloadEncoding;

GatewayHttpResponse Reply(int status, const Json& body)
{
    GatewayHttpResponse response;
    response.status = status;
    response.body = body.dump(4);
    return response;
}
GatewayHttpResponse Error(int status, HttpErrorCode code, const std::string& message)
{
    WARNLOG("HTTP 请求失败：http_status=%d code=%d 原因=%s", status, static_cast<int>(code), message.c_str());
    return MakeHttpErrorResponse(status, code, message);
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
        case PayloadEncoding::kCbor:
            return "cbor";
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
        case PayloadEncoding::kCbor:
            return "application/cbor";
        case PayloadEncoding::kUnspecified:
            break;
    }
    throw std::logic_error("结果编码未指定或未知");
}
HttpErrorCode PublicExecutionCode(ExecutionCode code)
{
    switch (code) {
        case ExecutionCode::kInvalidArgument:
            return HttpErrorCode::kInvalidArgument;
        case ExecutionCode::kNotFound:
            return HttpErrorCode::kNotFound;
        case ExecutionCode::kUnavailable:
        case ExecutionCode::kCancelled:
        case ExecutionCode::kStopping:
        case ExecutionCode::kNotDispatched:
            return HttpErrorCode::kUnavailable;
        case ExecutionCode::kExecutionFailed:
            return HttpErrorCode::kExecutionFailed;
        case ExecutionCode::kTimeout:
            return HttpErrorCode::kTimeout;
        case ExecutionCode::kTransportFailure:
        case ExecutionCode::kInstanceMismatch:
            return HttpErrorCode::kTransportFailure;
        case ExecutionCode::kSucceeded:
        case ExecutionCode::kInternal:
            return HttpErrorCode::kInternal;
    }
    return HttpErrorCode::kInternal;
}

GatewayHttpResponse ReplyJobFailure(const JobRecord& record, std::int64_t elapsedMs)
{
    const auto& failure = *record.Failure();
    const auto code = PublicExecutionCode(failure.execution.code);
    int status = 500;
    switch (code) {
        case HttpErrorCode::kInvalidArgument:
            status = 400;
            break;
        case HttpErrorCode::kNotFound:
            status = 404;
            break;
        case HttpErrorCode::kUnavailable:
            status = 503;
            break;
        case HttpErrorCode::kTimeout:
            status = 504;
            break;
        case HttpErrorCode::kTransportFailure:
            status = 502;
            break;
        default:
            break;
    }
    ERRLOG(
        "HTTP 计算失败：plugin_id=%s job_id=%s request_id=%s 耗时=%lldms 原因=%s",
        record.selection.release.pluginId.c_str(), record.jobId.c_str(), record.requestId.c_str(),
        static_cast<long long>(elapsedMs), failure.message.c_str()
    );
    if (failure.execution.externalCode) {
        ERRLOG("模型返回码：request_id=%s return_code=%d", record.requestId.c_str(), *failure.execution.externalCode);
    }
    if (!failure.execution.diagnostics.empty()) {
        ERRLOG("模型诊断：request_id=%s %s", record.requestId.c_str(), failure.execution.diagnostics.c_str());
    }
    return MakeHttpErrorResponse(status, code, failure.message);
}

GatewayHttpResponse RootInvocationError(
    const RootInvocationFailure& failure, const std::string& pluginId, std::int64_t elapsedMs
)
{
    if (failure.code == RootInvocationFailureCode::kExecution && failure.job) {
        return ReplyJobFailure(*failure.job, elapsedMs);
    }
    int status = 500;
    auto code = HttpErrorCode::kInternal;
    switch (failure.code) {
        case RootInvocationFailureCode::kInvalidArgument:
            status = 400;
            code = HttpErrorCode::kInvalidArgument;
            break;
        case RootInvocationFailureCode::kNotFound:
            status = 404;
            code = HttpErrorCode::kNotFound;
            break;
        case RootInvocationFailureCode::kUnavailable:
        case RootInvocationFailureCode::kCancelled:
            status = 503;
            code = HttpErrorCode::kUnavailable;
            break;
        case RootInvocationFailureCode::kOutputNotAcceptable:
            status = 406;
            code = HttpErrorCode::kNotAcceptable;
            break;
        case RootInvocationFailureCode::kEncodingMismatch:
            status = 415;
            code = HttpErrorCode::kUnsupportedMediaType;
            break;
        case RootInvocationFailureCode::kInternal:
        case RootInvocationFailureCode::kExecution:
            break;
    }
    WARNLOG(
        "HTTP 计算拒绝或中止：plugin_id=%s http_status=%d code=%d 耗时=%lldms 原因=%s", pluginId.c_str(), status,
        static_cast<int>(code), static_cast<long long>(elapsedMs), failure.message.c_str()
    );
    return MakeHttpErrorResponse(status, code, failure.message);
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
            case HttpAction::kInvokePlugin: {
                auto response = InvokePlugin(request);
                response.headers.emplace_back("Vary", "Accept");
                return response;
            }
            case HttpAction::kProbe:
                // 探针由 HttpServer 消费正式 ready 状态，不经过 Gateway。
                break;
        }
        return Error(404, HttpErrorCode::kNotFound, "接口路径不存在");
    } catch (const std::exception& error) {
        ERRLOG("HTTP v4 适配异常：%s", error.what());
        return Error(500, HttpErrorCode::kInternal, "HTTP 请求处理失败");
    } catch (...) {
        ERRLOG("HTTP v4 适配发生未知异常");
        return Error(500, HttpErrorCode::kInternal, "HTTP 请求处理发生未知异常");
    }
}
GatewayHttpResponse HttpGateway::GetMetrics()
{
    const auto results = m_queries.results ? m_queries.results() : JobResultSnapshot{};
    const auto tasks = m_queries.tasks ? m_queries.tasks() : TaskCoordinatorSnapshot{};
    const auto payload = m_queries.payload ? m_queries.payload() : PlatformPayloadStatistics{};
    const auto delivery = m_queries.delivery ? m_queries.delivery() : NodeTaskDeliverySnapshot{};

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
    const auto sending = m_queries.sending ? m_queries.sending() : HttpSendSnapshot{};
    Json resultDeliveryMetrics{
        {"buffered_size", results.size},
        {"entries", results.entries},
        {"hot_size", results.resources.hotBytes},
        {"hot_entries", results.resources.hotEntries},
        {"cold_size", results.resources.cold.usedSize},
        {"cold_reserved_size", results.resources.cold.reservedSize},
        {"waiting_for_storage", results.resources.waitingForStorage},
        {"sending_window_size", sending.bufferedBytes},
        {"active_senders", sending.activeSenders}
    };
    const Json message{
        {"tasks", std::move(taskMetrics)},
        {"delivery", std::move(deliveryMetrics)},
        {"payload", std::move(payloadMetrics)},
        {"worker_projection", std::move(projectionMetrics)},
        {"result_delivery", std::move(resultDeliveryMetrics)}
    };
    return Reply(200, message);
}
GatewayHttpResponse HttpGateway::InvokePlugin(GatewayHttpRequest& request)
{
    if (!request.inputEncoding) {
        return Error(400, HttpErrorCode::kInvalidArgument, "提交缺少输入编码");
    }
    const auto startedAt = std::chrono::steady_clock::now();
    INFOLOG("HTTP 计算开始：plugin_id=%s input_bytes=%zu", request.route.pluginId.c_str(), request.body.size());
    RootInvocationRequest invocation;
    invocation.pluginId = request.route.pluginId;
    invocation.inputEncoding = *request.inputEncoding;
    invocation.inputData = std::move(request.body);
    invocation.requestedOutputEncoding = request.requestedOutputEncoding;
    invocation.deadline = request.receivedAt + m_timeout;
    invocation.stopRequested = std::move(request.stopRequested);
    invocation.inputTransferred = std::move(request.inputTransferred);
    auto result = m_jobService.InvokeRoot(std::move(invocation));
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
    if (const auto* failure = std::get_if<RootInvocationFailure>(&result)) {
        return RootInvocationError(*failure, request.route.pluginId, elapsedMs);
    }
    auto success = std::get<RootInvocationSuccess>(std::move(result));
    INFOLOG(
        "HTTP 计算结果已接管：job_id=%s request_id=%s plugin_id=%s version=%s operation=%s result_bytes=%zu "
        "elapsed_ms=%lld",
        success.job.jobId.c_str(), success.job.requestId.c_str(), success.job.selection.release.pluginId.c_str(),
        success.job.selection.release.version.c_str(), success.job.selection.operation.c_str(),
        success.result.ByteSize(), static_cast<long long>(elapsedMs)
    );
    GatewayHttpResponse response;
    // 成功结果已由 JobRegistry 核对冻结输出编码，HTTP 直接投影同一合同。
    response.contentType = ContentType(success.job.expectedOutputEncoding);
    response.invocation = HttpInvocationContext{success.job.jobId, success.job.requestId};
    response.body = std::move(success.result);
    return response;
}
GatewayHttpResponse HttpGateway::ListPlugins(const std::string& pluginId)
{
    constexpr std::size_t kMaxProfiles = 256;
    constexpr std::size_t kMaxBodyBytes = 16 * 1024 * 1024;
    GatewayHttpResponse response;
    {
        auto listed = m_nodeService.ListPluginPublications(kMaxProfiles, pluginId);
        const auto* publications = std::get_if<std::vector<AvailablePluginPublication>>(&listed);
        if (!publications) {
            return Error(503, HttpErrorCode::kUnavailable, "插件目录超过单次响应的容量档位上限");
        }
        std::map<std::string, Json> plugins;
        for (const auto& descriptor : *publications) {
            auto [found, inserted] = plugins.try_emplace(descriptor.release.pluginId);
            if (inserted) {
                found->second = {
                    {"plugin_id", descriptor.release.pluginId},
                    {"display_name", descriptor.displayName},
                    {"releases", Json::array()}
                };
            }
            auto& releases = found->second["releases"];
            auto release = std::find_if(releases.begin(), releases.end(), [&](const Json& item) {
                return item["version"] == descriptor.release.version;
            });
            if (release == releases.end()) {
                Json operations = Json::array();
                for (const auto& operation : descriptor.operations) {
                    Json outputs = Json::array();
                    for (const auto encoding : operation.outputEncodings) {
                        outputs.push_back(EncodingName(encoding));
                    }
                    operations.push_back(
                        {{"name", operation.name},
                         {"input_encoding", EncodingName(operation.inputEncoding)},
                         {"output_encoding", EncodingName(operation.outputEncoding)},
                         {"output_encodings", std::move(outputs)}}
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
            response = found == plugins.end() ? Error(404, HttpErrorCode::kNotFound, "没有该插件的在线发布")
                                              : Reply(200, found->second);
        } else {
            Json rows = Json::array();
            for (auto& [id, descriptor] : plugins) {
                (void)id;
                rows.push_back(std::move(descriptor));
            }
            response = Reply(200, {{"plugins", std::move(rows)}});
        }
    }
    if (std::get<std::string>(response.body).size() > kMaxBodyBytes) {
        return Error(503, HttpErrorCode::kUnavailable, "插件目录超过单次响应字节额度");
    }
    return response;
}
}  // namespace dcp
