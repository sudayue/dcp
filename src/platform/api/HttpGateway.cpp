
#include "HttpGateway.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "HttpServer.h"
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
constexpr std::string_view kPluginsPath = "/api/dcp/v3/plugins";
constexpr std::string_view kJobsPrefix = "/api/dcp/v3/jobs/";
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
    return encoding == PayloadEncoding::kProtobuf ? "protobuf" : "json";
}
std::string_view ContentType(PayloadEncoding encoding)
{
    return encoding == PayloadEncoding::kProtobuf ? "application/x-protobuf" : "application/json";
}
Json SchemaJson(const PayloadSchema& schema)
{
    return {{"id", schema.id}, {"version", schema.version}, {"encoding", EncodingName(schema.encoding)}};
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
        {"result_retention_ms", record.resultRetention.count()},
        {"created_at", EpochMs(record.createdAt)},
        {"updated_at", EpochMs(record.updatedAt)}
    };
    if (record.finishedAt) {
        output["completed_at"] = EpochMs(*record.finishedAt);
    }
    if (record.result) {
        const auto& result = *record.result;
        output["result_bytes"] = result.bytes;
        output["result_schema"] = SchemaJson(result.schema);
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

bool ParseUnsigned(std::string_view text, std::uint64_t maximum, std::uint64_t& value)
{
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value > 0 &&
           value <= maximum;
}
std::optional<ExecutionCall> ParseSubmission(
    const GatewayHttpRequest& request, const std::string& pluginId, std::string& error
)
{
    constexpr std::array<std::string_view, 9> kRequiredHeaders{"content-type",        "dcp-plugin-version",
                                                               "dcp-package-digest",  "dcp-operation",
                                                               "dcp-input-schema",    "dcp-input-schema-version",
                                                               "dcp-request-id",      "dcp-timeout-ms",
                                                               "dcp-max-result-bytes"};
    std::map<std::string, std::string> fields;
    for (const auto& [name, value] : request.headers) {
        const auto normalized = LowerAscii(name);
        if (std::find(kRequiredHeaders.begin(), kRequiredHeaders.end(), normalized) == kRequiredHeaders.end()) {
            continue;
        }
        if (value.size() > 512 || !fields.emplace(normalized, value).second) {
            error = "提交元数据字段重复或过长";
            return std::nullopt;
        }
    }
    for (const auto name : kRequiredHeaders) {
        if (fields.find(std::string(name)) == fields.end()) {
            error = "提交缺少必需字段：" + std::string(name);
            return std::nullopt;
        }
    }
    ExecutionCall invocation;
    invocation.target = {pluginId, fields.at("dcp-plugin-version"), fields.at("dcp-package-digest")};
    invocation.request.requestId = fields.at("dcp-request-id");
    invocation.request.operation = fields.at("dcp-operation");
    PayloadSchema inputSchema;
    inputSchema.id = fields.at("dcp-input-schema");
    const auto& requestId = invocation.request.requestId;
    const bool validRequestId = !requestId.empty() && requestId.size() <= 128 &&
                                std::all_of(requestId.begin(), requestId.end(), [](unsigned char character) {
                                    return character >= 33 && character <= 126;
                                });
    if (!IsValidPluginId(pluginId) || !IsValidPluginVersion(invocation.target.version) ||
        !IsValidPackageDigest(invocation.target.packageDigest) || !IsValidPluginId(invocation.request.operation) ||
        !IsValidPluginId(inputSchema.id) || !validRequestId) {
        error = "提交的插件标识、精确发布或业务关联字段无效";
        return std::nullopt;
    }
    std::uint64_t schemaVersion = 0;
    std::uint64_t resultBytes = 0;
    if (!ParseUnsigned(
            fields.at("dcp-input-schema-version"), std::numeric_limits<std::uint32_t>::max(), schemaVersion
        ) ||
        !ParseUnsigned(fields.at("dcp-timeout-ms"), std::numeric_limits<int>::max(), invocation.remainingTimeoutMs) ||
        !ParseUnsigned(fields.at("dcp-max-result-bytes"), std::numeric_limits<int>::max(), resultBytes)) {
        error = "提交的 schema 版本、期限或结果字节预算无效";
        return std::nullopt;
    }
    inputSchema.version = static_cast<std::uint32_t>(schemaVersion);
    invocation.maxResultBytes = static_cast<std::size_t>(resultBytes);
    const auto contentType = LowerAscii(fields.at("content-type"));
    if (contentType == "application/x-protobuf") {
        inputSchema.encoding = PayloadEncoding::kProtobuf;
    } else if (contentType == "application/json" || contentType == "application/json; charset=utf-8") {
        inputSchema.encoding = PayloadEncoding::kJson;
    } else {
        error = "提交 Content-Type 不支持";
        return std::nullopt;
    }
    invocation.request.input = execution_contract::ExecutionPayload(std::move(inputSchema), std::string(request.body));
    return invocation;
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
                    lease->MarkDownloadFailed();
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

HttpGateway::HttpGateway(NodeService& nodes, JobService& jobs, HttpGatewayQueries queries)
    : m_nodeService(nodes)
    , m_jobService(jobs)
    , m_queries(std::move(queries))
{
}
void HttpGateway::RegisterRoutes(HttpServer& server)
{
    server.HandlePost(
        R"(/api/dcp/v3/plugins/[^/]+/jobs)",
        [this](const httplib::Request& request, httplib::Response& response, const HttpServer::BodyReader& reader) {
            GatewayHttpRequest input;
            input.receivedAt = JobTimePoint::clock::now();
            input.headers.assign(request.headers.begin(), request.headers.end());
            const auto prefix = kPluginsPath.size() + 1;
            const auto pluginId = request.path.substr(prefix, request.path.size() - prefix - 5);
            std::string error;
            auto invocation = ParseSubmission(input, pluginId, error);
            if (!invocation) {
                WriteResponse(Error(400, "invalid_argument", error), response);
                return;
            }
            // 头字段有效后才领取读取预算；最终 Job 准入仍复核读取期间可能变化的目录。
            auto body = reader();
            if (!body) {
                return;
            }
            invocation->request.input.InlineData() = std::move(*body);
            WriteResponse(SubmitInvocation(std::move(*invocation), input.receivedAt), response);
        }
    );
    server.HandleAllMethods(R"(/api/dcp/v3/.*)", [this](const httplib::Request& request, httplib::Response& response) {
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
        if (path == "/api/dcp/v3/metrics") {
            if (request.method != "GET" && request.method != "HEAD") {
                return MethodNotAllowed("GET, HEAD");
            }
            const auto storage = (m_queries.results ? m_queries.results() : JobResultStoreSnapshot{});
            const auto tasks = (m_queries.tasks ? m_queries.tasks() : TaskCoordinatorSnapshot{});
            const auto data = (m_queries.data ? m_queries.data() : PlatformDataStatistics{});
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
                      {"data",
                       {{"stored_bytes", data.storedBytes},
                        {"objects", data.objects},
                        {"leases", data.leases},
                        {"client_transfers", data.clientTransfers},
                        {"server_transfers", data.serverTransfers},
                        {"bytes_read", data.bytesRead},
                        {"bytes_served", data.bytesServed}}},
                      {"worker_projection",
                       {{"available", (m_queries.projectionAvailable && m_queries.projectionAvailable())},
                        {"converged", (m_queries.projectionConverged && m_queries.projectionConverged())}}},
                      {"result_store",
                       {{"used_bytes", storage.usedBytes},
                        {"reserved_bytes", storage.reservedBytes},
                        {"entries", storage.entries},
                        {"active_downloads", storage.activeDownloads},
                        {"cleanup_failures", storage.cleanupFailures},
                        {"download_failures", storage.downloadFailures},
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
            constexpr std::string_view kSubmitSuffix = "/jobs";
            if (pluginId.size() > kSubmitSuffix.size() &&
                std::string_view(pluginId).substr(pluginId.size() - kSubmitSuffix.size()) == kSubmitSuffix) {
                pluginId.resize(pluginId.size() - kSubmitSuffix.size());
                return request.method == "POST" ? SubmitJob(request, pluginId) : MethodNotAllowed("POST");
            }
            if (IsValidPluginId(pluginId)) {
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
        ERRLOG("HTTP v3 适配异常：%s", error.what());
        return Error(500, "internal_error", "HTTP 请求处理失败");
    } catch (...) {
        return Error(500, "internal_error", "HTTP 请求处理发生未知异常");
    }
}
GatewayHttpResponse HttpGateway::SubmitJob(const GatewayHttpRequest& request, const std::string& pluginId)
{
    std::string error;
    auto invocation = ParseSubmission(request, pluginId, error);
    if (!invocation) {
        return Error(400, "invalid_argument", error);
    }
    return SubmitInvocation(std::move(*invocation), request.receivedAt);
}

GatewayHttpResponse HttpGateway::SubmitInvocation(
    execution_contract::ExecutionCall invocation, std::chrono::steady_clock::time_point receivedAt
)
{
    const auto selected = execution_contract::MakePluginSelection(invocation);
    const auto requestId = invocation.request.requestId;
    const auto deadline = receivedAt + std::chrono::milliseconds(invocation.remainingTimeoutMs);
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
              {"result_retention_ms", started.resultRetention.count()},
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
    response.contentType = ContentType(result.schema.encoding);
    response.headers = {
        {"DCP-Plugin-Id", record->selection.release.pluginId},
        {"DCP-Plugin-Version", record->selection.release.version},
        {"DCP-Package-Digest", record->selection.release.packageDigest},
        {"DCP-Operation", record->selection.operation},
        {"DCP-Request-Id", record->requestId},
        {"DCP-Result-Schema", result.schema.id},
        {"DCP-Result-Schema-Version", std::to_string(result.schema.version)},
        {"DCP-Result-Bytes", std::to_string(result.bytes)},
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
                {"display_name", descriptor.metadata.displayName},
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
                     {"input", SchemaJson(operation.input)},
                     {"output", SchemaJson(operation.output)}}
                );
            }
            releases.push_back(
                {{"version", descriptor.release.version},
                 {"package_digest", descriptor.release.packageDigest},
                 {"source", PluginSourceName(descriptor.metadata.source)},
                 {"adapter", descriptor.metadata.adapter},
                 {"operations", std::move(operations)},
                 {"capacity_profiles", Json::array()}}
            );
            release = std::prev(releases.end());
        }
        const auto& limits = descriptor.limits;
        (*release)["capacity_profiles"].push_back(
            {{"max_running", limits.maxRunning},
             {"max_queued", limits.maxQueued},
             {"max_queued_bytes", limits.maxQueuedBytes},
             {"max_input_bytes", limits.maxInputBytes},
             {"max_result_bytes", limits.maxResultBytes}}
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
