
#include "HttpGateway.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "HttpServer.h"
#include "contracts/ValueFormat.h"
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
constexpr std::string_view kPluginsPath = "/api/dcp/v4/plugins";
constexpr std::string_view kJobsPrefix = "/api/dcp/v4/jobs/";
constexpr std::size_t kDownloadChunkBytes = 64 * 1024;

std::string LowerAscii(std::string value)
{
    for (auto& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }
    return value;
}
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
GatewayHttpResponse MethodNotAllowed(const std::string& allowed)
{
    auto response = Error(405, "method_not_allowed", "该接口不支持此 HTTP 方法");
    response.headers.emplace_back("Allow", allowed);
    return response;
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
std::string_view StateName(JobState state)
{
    switch (state) {
        case JobState::kPending:
            return "queued";
        case JobState::kRunning:
        case JobState::kPublishing:
            return "running";
        case JobState::kSucceeded:
            return "succeeded";
        case JobState::kFailed:
            return "failed";
        case JobState::kTimedOut:
            return "timed_out";
        case JobState::kCancelled:
            return "cancelled";
    }
    return "failed";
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
std::int64_t EpochMs(JobWallTimePoint time)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}
Json JobJson(const JobRecord& record)
{
    Json output{
        {"job_id", record.jobId},
        {"request_id", record.requestId},
        {"state", StateName(record.state)},
        {"progress",
         {{"stage", record.progress.stage}, {"completed", record.progress.completed}, {"total", record.progress.total}}
        },
        {"plugin_id", record.selection.release.pluginId},
        {"version", record.selection.release.version},
        {"package_digest", record.selection.release.packageDigest},
        {"operation", record.selection.operation},
        {"result_retention", record.resultRetention.count()},
        {"created_at", EpochMs(record.createdAt)},
        {"updated_at", EpochMs(record.updatedAt)}
    };
    if (record.finishedAt) {
        output["completed_at"] = EpochMs(*record.finishedAt);
    }
    if (record.result) {
        const auto& result = *record.result;
        output["result_size"] = result.size;
        output["result_encoding"] = EncodingName(result.encoding);
        output["result_expires_at"] = EpochMs(result.expiresAtWall);
        output["result_expired"] = record.resultExpired;
        output["execution_receipt"] = {
            {"plugin_id", result.receipt.target.pluginId},
            {"version", result.receipt.target.version},
            {"package_digest", result.receipt.target.packageDigest},
            {"operation", result.receipt.operation},
            {"plugin_instance_id", result.receipt.pluginInstanceId}
        };
    }
    if (record.executionCode && *record.executionCode != ExecutionCode::kSucceeded) {
        Json error{
            {"code", CodeName(*record.executionCode)},
            {"message", record.errorMessage},
            {"stage", FailureStageName(record.failureStage)},
            {"execution_may_continue", record.executionMayContinue}
        };
        if (record.externalCode) {
            error["external_code"] = *record.externalCode;
        }
        if (!record.diagnostics.empty()) {
            error["diagnostics"] = record.diagnostics;
        }
        output["error"] = std::move(error);
    }
    return output;
}

std::variant<PayloadEncoding, GatewayHttpResponse> ReadContentEncoding(const GatewayHttpRequest& request)
{
    std::optional<std::string> contentType;
    for (const auto& [name, value] : request.headers) {
        if (LowerAscii(name) != "content-type") {
            continue;
        }
        if (contentType || value.size() > 512) {
            return Error(400, "invalid_argument", "Content-Type 重复或过长");
        }
        contentType = LowerAscii(value);
    }
    if (!contentType) {
        return Error(400, "invalid_argument", "提交缺少 Content-Type");
    }
    if (*contentType == "application/json" || *contentType == "application/json; charset=utf-8") {
        return PayloadEncoding::kJson;
    }
    if (*contentType == "application/x-protobuf") {
        return PayloadEncoding::kProtobuf;
    }
    if (*contentType == "application/octet-stream") {
        return PayloadEncoding::kBinary;
    }
    return Error(415, "unsupported_media_type", "Content-Type 不支持");
}
void WriteResponse(GatewayHttpResponse output, httplib::Response& response)
{
    response.status = output.status;
    for (const auto& [name, value] : output.headers) {
        response.set_header(name, value);
    }
    if (!output.result) {
        response.set_content(std::move(output.body), output.contentType);
        return;
    }
    auto lease = std::shared_ptr<JobResultLease>(std::move(output.result));
    response.set_content_provider(
        lease->Size(), output.contentType,
        [lease](std::size_t offset, std::size_t length, httplib::DataSink& sink) {
            std::array<char, kDownloadChunkBytes> buffer{};
            std::size_t sent = 0;
            while (sent < length) {
                std::size_t read = 0;
                std::string error;
                if (!lease->Read(offset + sent, buffer.data(), std::min(buffer.size(), length - sent), read, error) ||
                    read == 0 || !sink.write(buffer.data(), read)) {
                    lease->MarkReadFailed();
                    ERRLOG("结果下载未完成：%s", error.c_str());
                    return false;
                }
                sent += read;
            }
            return true;
        }
    );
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
void HttpGateway::RegisterRoutes(HttpServer& server)
{
    server.HandlePost(
        R"(/api/dcp/v4/plugins/[^/]+/[^/]+)",
        [this](const httplib::Request& request, httplib::Response& response, const HttpServer::BodyReader& reader) {
            GatewayHttpRequest input;
            input.receivedAt = JobTimePoint::clock::now();
            input.headers.assign(request.headers.begin(), request.headers.end());
            input.method = request.method;
            input.path = request.path;
            auto encoding = ReadContentEncoding(input);
            if (auto* error = std::get_if<GatewayHttpResponse>(&encoding)) {
                WriteResponse(std::move(*error), response);
                return;
            }
            auto body = reader();
            if (!body) {
                return;
            }
            input.body = *body;
            WriteResponse(Handle(input), response);
        }
    );
    server.HandleAllMethods(R"(/api/dcp/v4/.*)", [this](const httplib::Request& request, httplib::Response& response) {
        GatewayHttpRequest input;
        input.receivedAt = JobTimePoint::clock::now();
        input.method = request.method;
        input.path = request.path;
        input.body = request.body;
        input.headers.assign(request.headers.begin(), request.headers.end());
        auto output = Handle(input);
        WriteResponse(std::move(output), response);
    });
}
GatewayHttpResponse HttpGateway::Handle(const GatewayHttpRequest& request)
{
    try {
        const std::string_view path = request.path;
        if (path == "/api/dcp/v4/metrics") {
            if (request.method != "GET" && request.method != "HEAD") {
                return MethodNotAllowed("GET, HEAD");
            }
            const auto storage = (m_queries.results ? m_queries.results() : JobResultStoreSnapshot{});
            const auto tasks = (m_queries.tasks ? m_queries.tasks() : TaskCoordinatorSnapshot{});
            const auto payload = (m_queries.payload ? m_queries.payload() : PlatformPayloadStatistics{});
            const auto delivery = m_queries.delivery ? m_queries.delivery() : NodeTaskDeliverySnapshot{};
            return Reply(
                200, {{"tasks",
                       {{"root_trees", tasks.rootTrees},
                        {"records", tasks.taskRecords},
                        {"active_calls", tasks.activeCalls},
                        {"compute_invocations", tasks.computeInvocations},
                        {"awaiting_execution_exit", tasks.awaitingExecutionExit},
                        {"unknown_executions", tasks.unknownExecutions},
                        {"returned_executions", tasks.returnedExecutions},
                        {"cancelling_executions", tasks.cancellingExecutions}}},
                      {"delivery",
                       {{"queued", delivery.queued},
                        {"offered", delivery.offered},
                        {"receiving", delivery.receiving},
                        {"authorized", delivery.authorized},
                        {"execution_claimed", delivery.executionClaimed},
                        {"cancelled", delivery.cancelled},
                        {"result_received", delivery.resultReceived},
                        {"reported", delivery.reported},
                        {"pending_confirmations", delivery.pendingConfirmations},
                        {"waiting_fetch", delivery.waitingFetch}}},
                      {"payload",
                       {{"cached_size", payload.cachedSize},
                        {"reserved_size", payload.reservedSize},
                        {"registered_files", payload.registeredFiles},
                        {"active_reads", payload.activeReads}}},
                      {"worker_projection",
                       {{"available", (m_queries.projectionAvailable && m_queries.projectionAvailable())},
                        {"converged", (m_queries.projectionConverged && m_queries.projectionConverged())}}},
                      {"result_store",
                       {{"used_size", storage.usedSize},
                        {"reserved_size", storage.reservedSize},
                        {"entries", storage.entries},
                        {"active_downloads", storage.activeReaders},
                        {"cleanup_failures", storage.cleanupFailures},
                        {"download_failures", storage.readFailures},
                        {"cleanup_failed", storage.cleanupFailed}}}}
            );
        }
        if (path == kPluginsPath) {
            return request.method == "GET" || request.method == "HEAD" ? ListPlugins({})
                                                                       : MethodNotAllowed("GET, HEAD");
        }
        const auto pluginPrefix = std::string(kPluginsPath) + "/";
        if (path.substr(0, pluginPrefix.size()) == pluginPrefix) {
            auto pluginId = std::string(path.substr(pluginPrefix.size()));
            const auto separator = pluginId.find('/');
            if (separator != std::string::npos) {
                const auto operation = pluginId.substr(separator + 1);
                pluginId.resize(separator);
                if (IsValidIdentifier(pluginId) && IsValidIdentifier(operation)) {
                    return request.method == "POST" ? SubmitJob(request, pluginId, operation)
                                                    : MethodNotAllowed("POST");
                }
            }
            if (pluginId == "acoustic") {
                pluginId = "dcp.acoustic";
            }
            if (IsValidIdentifier(pluginId)) {
                return request.method == "GET" || request.method == "HEAD" ? ListPlugins(pluginId)
                                                                           : MethodNotAllowed("GET, HEAD");
            }
        }
        if (path.substr(0, kJobsPrefix.size()) == kJobsPrefix) {
            auto jobId = std::string(path.substr(kJobsPrefix.size()));
            constexpr std::string_view kCancelSuffix = "/cancel";
            if (jobId.size() > kCancelSuffix.size() &&
                std::string_view(jobId).substr(jobId.size() - kCancelSuffix.size()) == kCancelSuffix) {
                jobId.resize(jobId.size() - kCancelSuffix.size());
                if (IsValidUuid(jobId)) {
                    if (request.method != "POST") {
                        return MethodNotAllowed("POST");
                    }
                    const auto record = m_jobService.CancelJob(jobId);
                    return record ? Reply(200, JobJson(*record)) : Error(404, "not_found", "Job不存在");
                }
            }
            bool result = false;
            constexpr std::string_view kResultSuffix = "/result";
            if (jobId.size() > kResultSuffix.size() &&
                std::string_view(jobId).substr(jobId.size() - kResultSuffix.size()) == kResultSuffix) {
                jobId.resize(jobId.size() - kResultSuffix.size());
                result = true;
            }
            if (IsValidUuid(jobId)) {
                if (request.method != "GET" && request.method != "HEAD") {
                    return MethodNotAllowed("GET, HEAD");
                }
                return result ? ReadResult(jobId) : QueryJob(jobId);
            }
        }
        return Error(404, "not_found", "接口路径不存在");
    } catch (const std::exception& error) {
        ERRLOG("HTTP v4 适配异常：%s", error.what());
        return Error(500, "internal_error", "HTTP 请求处理失败");
    } catch (...) {
        return Error(500, "internal_error", "HTTP 请求处理发生未知异常");
    }
}
GatewayHttpResponse HttpGateway::SubmitJob(
    const GatewayHttpRequest& request, const std::string& pluginName, const std::string& operation
)
{
    auto parsed = ReadContentEncoding(request);
    if (auto* error = std::get_if<GatewayHttpResponse>(&parsed)) {
        return std::move(*error);
    }
    std::string pluginId = pluginName;
    if (pluginName == "acoustic") {
        pluginId = "dcp.acoustic";
    }
    ExecutionCall invocation;
    invocation.frozenReleases = m_nodeService.FreezeReleases();
    const auto release = invocation.frozenReleases->find(pluginId);
    if (release == invocation.frozenReleases->end()) {
        return Error(404, "not_found", "没有该插件的在线发布");
    }
    invocation.target = release->second;
    invocation.request.operation = operation;
    const PluginSelection selection{invocation.target, operation};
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
    const auto encoding = std::get<PayloadEncoding>(parsed);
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
    invocation.request.inputData = std::string(request.body);
    return SubmitInvocation(std::move(invocation), request.receivedAt);
}

GatewayHttpResponse HttpGateway::SubmitInvocation(
    execution_contract::ExecutionCall invocation, std::chrono::steady_clock::time_point receivedAt
)
{
    const auto selected = execution_contract::MakePluginSelection(invocation);
    const auto requestId = invocation.request.requestId;
    const auto deadline = receivedAt + std::chrono::milliseconds(invocation.remainingTimeout);
    const auto started = m_jobService.StartJob(std::move(invocation), deadline);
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
    const auto statusUrl = std::string(kJobsPrefix) + started.jobId;
    return Reply(
        202, {{"job_id", started.jobId},
              {"request_id", requestId},
              {"state", "queued"},
              {"plugin_id", selected.release.pluginId},
              {"version", selected.release.version},
              {"package_digest", selected.release.packageDigest},
              {"operation", selected.operation},
              {"result_retention", started.resultRetention.count()},
              {"status_url", statusUrl},
              {"result_url", statusUrl + "/result"}}
    );
}
GatewayHttpResponse HttpGateway::QueryJob(const std::string& jobId)
{
    const auto record = m_jobService.GetJob(jobId);
    return record ? Reply(200, JobJson(*record)) : Error(404, "not_found", "Job 不存在或重启后无法识别");
}
GatewayHttpResponse HttpGateway::ReadResult(const std::string& jobId)
{
    const auto record = m_jobService.GetJob(jobId);
    if (!record) {
        return Error(404, "not_found", "Job 不存在或重启后无法识别");
    }
    if (record->state != JobState::kSucceeded) {
        return Reply(409, JobJson(*record));
    }
    auto read = m_jobService.GetResult(jobId);
    if (const auto* failure = std::get_if<JobResultFailure>(&read)) {
        switch (failure->code) {
            case JobResultCode::kNotFound:
                return Error(404, "not_found", failure->message);
            case JobResultCode::kNotReady:
            case JobResultCode::kFailed:
                return Reply(409, JobJson(*record));
            case JobResultCode::kExpired:
                return Error(410, "result_expired", failure->message);
            case JobResultCode::kUnavailable:
                return Error(503, "resource_exhausted", failure->message);
            case JobResultCode::kStorageError:
                return Error(500, "storage_error", failure->message);
        }
    }
    if (!record->result) {
        return Error(500, "storage_error", "成功 Job 缺少结果元数据");
    }
    const auto& result = *record->result;
    GatewayHttpResponse response;
    response.contentType = ContentType(result.encoding);
    response.headers = {
        {"DCP-Plugin-Id", record->selection.release.pluginId},
        {"DCP-Plugin-Version", record->selection.release.version},
        {"DCP-Package-Digest", record->selection.release.packageDigest},
        {"DCP-Operation", record->selection.operation},
        {"DCP-Request-Id", record->requestId},
        {"DCP-Result-Encoding", std::string(EncodingName(result.encoding))},
        {"DCP-Result-Size", std::to_string(result.size)},
        {"DCP-Plugin-Instance-Id", result.receipt.pluginInstanceId}
    };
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
