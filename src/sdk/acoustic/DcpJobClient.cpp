#include "DcpJobClient.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Identity/Uuid.h"
#include "acoustic/Codec/SectionCodec.h"

namespace dcp::acoustic {
namespace {
using Json = nlohmann::json;
constexpr std::size_t kMaxMetadataBytes = 64 * 1024;
constexpr std::string_view kPluginsPath = "/api/dcp/v2/plugins/";
constexpr std::string_view kJobsPath = "/api/dcp/v2/jobs/";

bool CompatibleSchema(const Json& schema, std::string_view id)
{
    return schema.at("id").get<std::string>() == id && schema.at("version").get<unsigned>() == 1 &&
           schema.at("encoding").get<std::string>() == "protobuf";
}
bool DigestValid(std::string_view digest)
{
    return digest.size() == 64 && std::all_of(digest.begin(), digest.end(), [](char character) {
               return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
           });
}
bool IdentityMatches(const Json& body, const ImplementationInfo& implementation, const RemoteJobInfo& job)
{
    return body.at("plugin_id").get<std::string>() == implementation.pluginId &&
           body.at("version").get<std::string>() == implementation.version &&
           body.at("package_digest").get<std::string>() == implementation.packageDigest &&
           body.at("request_id").get<std::string>() == job.requestId &&
           body.at("job_id").get<std::string>() == job.jobId && body.at("operation").get<std::string>() == kTlOperation;
}
CalculationError HttpFailure(int status)
{
    if (status == 404) {
        return {CalculationErrorCode::kImplementationNotFound, "DCP 找不到所选发布或 Job；没有重新提交"};
    }
    if (status == 410) {
        return {CalculationErrorCode::kResultExpired, "DCP 成功结果的获取期限已结束"};
    }
    if (status == 429 || status == 503) {
        return {CalculationErrorCode::kCapacity, "DCP 容量不足，未自动重试"};
    }
    if (status == 400) {
        return {CalculationErrorCode::kInvalidArgument, "DCP 拒绝本次执行输入或合同"};
    }
    return {CalculationErrorCode::kRemoteFailure, "DCP 返回 HTTP 状态 " + std::to_string(status)};
}
std::string Header(const httplib::Headers& headers, const std::string& key)
{
    const auto found = headers.find(key);
    return found == headers.end() ? std::string{} : found->second;
}
bool HeaderBytesMatch(const httplib::Headers& headers, std::size_t bytes)
{
    const auto value = Header(headers, "DCP-Result-Bytes");
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    return result.ec == std::errc{} && result.ptr == value.data() + value.size() && parsed == bytes;
}
}  // namespace

DcpJobClient::DcpJobClient(ClientOptions options)
    : m_options(std::move(options))
    , m_client(std::make_unique<httplib::Client>(m_options.endpoint))
{
    m_client->set_keep_alive(false);
    m_client->set_follow_location(false);
    m_client->set_compress(false);
    m_client->set_decompress(false);
}

std::variant<DcpJobClient::HttpReply, CalculationError> DcpJobClient::Call(const std::string& method,
                                                                           const std::string& path,
                                                                           httplib::Headers headers, std::string body,
                                                                           std::size_t maxBytes,
                                                                           CalculationDeadline deadline)
{
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return CalculationError{CalculationErrorCode::kTimeout, "计算总期限已到达"};
    }
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
    const auto timeout = std::min(remaining, m_options.requestTimeout);
    m_client->set_connection_timeout(timeout);
    m_client->set_read_timeout(timeout);
    m_client->set_write_timeout(timeout);
    m_client->set_max_timeout(timeout);
    m_client->set_payload_max_length(maxBytes);
    // 0.47.0 的原始 send(Request) 不初始化总期限起点；Get/Post 才建立有效的超时状态。
    const auto response = method == "GET"
                              ? m_client->Get(path, headers)
                              : m_client->Post(path, headers, body.data(), body.size(), "application/x-protobuf");
    if (!response) {
        const bool expired = std::chrono::steady_clock::now() >= deadline ||
                             response.error() == httplib::Error::Timeout ||
                             response.error() == httplib::Error::ConnectionTimeout;
        return CalculationError{expired ? CalculationErrorCode::kTimeout : CalculationErrorCode::kTransport,
                                "DCP HTTP 调用未获得完整回执；未自动重试"};
    }
    if (response->body.size() > maxBytes) {
        return CalculationError{CalculationErrorCode::kProtocol, "DCP HTTP 回执超过读取预算"};
    }
    return HttpReply{response->status, std::move(response->body), std::move(response->headers)};
}

std::variant<ImplementationInfo, CalculationError> DcpJobClient::Discover(CalculationDeadline deadline)
{
    auto response = Call("GET", std::string(kPluginsPath) + m_options.pluginId, {}, {}, kMaxMetadataBytes, deadline);
    if (const auto* failure = std::get_if<CalculationError>(&response)) {
        return *failure;
    }
    const auto& reply = std::get<HttpReply>(response);
    if (reply.status != 200) {
        return HttpFailure(reply.status);
    }
    try {
        const auto body = Json::parse(reply.body);
        if (body.at("plugin_id").get<std::string>() != m_options.pluginId) {
            return CalculationError{CalculationErrorCode::kProtocol, "发现回执的插件逻辑身份不一致"};
        }
        std::vector<ImplementationInfo> compatible;
        for (const auto& release : body.at("releases")) {
            const auto version = release.at("version").get<std::string>();
            const auto digest = release.at("package_digest").get<std::string>();
            if (version.empty() || version.size() > 128 || !DigestValid(digest)) {
                return CalculationError{CalculationErrorCode::kProtocol, "发现回执的发布版本或摘要无效"};
            }
            if ((m_options.version && *m_options.version != version) ||
                (m_options.packageDigest && *m_options.packageDigest != digest)) {
                continue;
            }
            for (const auto& operation : release.at("operations")) {
                if (operation.at("name").get<std::string>() == kTlOperation &&
                    CompatibleSchema(operation.at("input"), kSectionTaskSchema) &&
                    CompatibleSchema(operation.at("output"), kSectionResultSchema)) {
                    compatible.push_back({m_options.pluginId, version, digest});
                    break;
                }
            }
        }
        if (compatible.empty()) {
            return CalculationError{CalculationErrorCode::kImplementationNotFound,
                                    "所选插件没有兼容的在线声场业务发布"};
        }
        if (compatible.size() != 1) {
            return CalculationError{CalculationErrorCode::kImplementationAmbiguous,
                                    "存在多个兼容在线发布，请明确指定 version 或 packageDigest"};
        }
        return std::move(compatible.front());
    } catch (const Json::exception&) {
        return CalculationError{CalculationErrorCode::kProtocol, "DCP 发现回执缺少有效字段"};
    }
}

JobSubmission DcpJobClient::Submit(const ImplementationInfo& implementation, const std::string& taskId,
                                   std::string payload, std::size_t maxResultBytes, CalculationDeadline deadline)
{
    JobSubmission submission;
    submission.job = {taskId, taskId, {}, RemoteJobState::kUnknown, false};
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) {
        submission.failure = CalculationError{CalculationErrorCode::kTimeout, "提交前计算期限已到达"};
        return submission;
    }
    httplib::Headers headers = {{"DCP-Plugin-Version", implementation.version},
                                {"DCP-Package-Digest", implementation.packageDigest},
                                {"DCP-Operation", std::string(kTlOperation)},
                                {"DCP-Input-Schema", std::string(kSectionTaskSchema)},
                                {"DCP-Input-Schema-Version", "1"},
                                {"DCP-Request-Id", taskId},
                                {"DCP-Timeout-Ms", std::to_string(remaining)},
                                {"DCP-Max-Result-Bytes", std::to_string(maxResultBytes)}};
    auto response = Call("POST", std::string(kPluginsPath) + implementation.pluginId + "/jobs", std::move(headers),
                         std::move(payload), kMaxMetadataBytes, deadline);
    if (const auto* failure = std::get_if<CalculationError>(&response)) {
        submission.failure = *failure;
        submission.job.executionMayContinue = true;
        submission.failure->executionMayContinue = true;
        return submission;
    }
    const auto& reply = std::get<HttpReply>(response);
    if (reply.status != 202) {
        submission.failure = HttpFailure(reply.status);
        submission.job.state = RemoteJobState::kFailed;
        submission.job.executionMayContinue = reply.status >= 500 && reply.status != 503;
        return submission;
    }
    try {
        const auto body = Json::parse(reply.body);
        const auto jobId = body.at("job_id").get<std::string>();
        if (dcp::IsValidUuid(jobId)) {
            submission.job.jobId = jobId;
        }
        if (submission.job.jobId.empty() || !IdentityMatches(body, implementation, submission.job) ||
            body.at("result_retention_ms").get<std::int64_t>() <= 0) {
            submission.failure =
                CalculationError{CalculationErrorCode::kProtocol, "DCP 接纳回执的关联或结果期限不一致"};
        } else {
            submission.job.state = RemoteJobState::kAccepted;
        }
    } catch (const Json::exception&) {
        submission.failure = CalculationError{CalculationErrorCode::kProtocol, "DCP 接纳回执无法解析"};
    }
    if (submission.failure) {
        submission.job.executionMayContinue = true;
    }
    return submission;
}

std::variant<JobSnapshot, CalculationError> DcpJobClient::Poll(RemoteJobInfo& job,
                                                               const ImplementationInfo& implementation,
                                                               CalculationDeadline deadline)
{
    auto response = Call("GET", std::string(kJobsPath) + job.jobId, {}, {}, kMaxMetadataBytes, deadline);
    if (const auto* failure = std::get_if<CalculationError>(&response)) {
        return *failure;
    }
    const auto& reply = std::get<HttpReply>(response);
    if (reply.status != 200) {
        return HttpFailure(reply.status);
    }
    try {
        const auto body = Json::parse(reply.body);
        if (!IdentityMatches(body, implementation, job)) {
            return CalculationError{CalculationErrorCode::kProtocol, "DCP 状态回执关联不一致"};
        }
        const auto state = body.at("state").get<std::string>();
        JobSnapshot snapshot;
        if (state == "queued" || state == "running") {
            return snapshot;
        }
        if (state == "failed" || state == "timed_out") {
            const auto& failure = body.at("error");
            const auto code =
                state == "timed_out" ? CalculationErrorCode::kTimeout : CalculationErrorCode::kRemoteFailure;
            snapshot.failure = CalculationError{code, failure.at("message").get<std::string>()};
            snapshot.failure->executionMayContinue = failure.at("execution_may_continue").get<bool>();
            if (failure.contains("external_code")) {
                snapshot.failure->externalCode = failure.at("external_code").get<std::int64_t>();
            }
            if (failure.contains("diagnostics")) {
                snapshot.failure->diagnostics = failure.at("diagnostics").get<std::string>();
            }
            snapshot.state = RemoteJobState::kFailed;
            job.state = snapshot.state;
            job.executionMayContinue = snapshot.failure->executionMayContinue;
            return snapshot;
        }
        if (state != "succeeded") {
            return CalculationError{CalculationErrorCode::kProtocol, "DCP 返回未知 Job 状态"};
        }
        const auto& receipt = body.at("execution_receipt");
        snapshot.instanceId = receipt.at("plugin_instance_id").get<std::string>();
        snapshot.resultBytes = body.at("result_bytes").get<std::size_t>();
        if (!dcp::IsValidUuid(snapshot.instanceId) ||
            receipt.at("plugin_id").get<std::string>() != implementation.pluginId ||
            receipt.at("version").get<std::string>() != implementation.version ||
            receipt.at("package_digest").get<std::string>() != implementation.packageDigest ||
            receipt.at("operation").get<std::string>() != kTlOperation ||
            !CompatibleSchema(body.at("result_schema"), kSectionResultSchema)) {
            return CalculationError{CalculationErrorCode::kProtocol, "DCP 成功回执的实现、实例或结果合同不一致"};
        }
        snapshot.state = RemoteJobState::kSucceeded;
        job.state = snapshot.state;
        job.executionMayContinue = false;
        if (body.at("result_expired").get<bool>()) {
            return CalculationError{CalculationErrorCode::kResultExpired, "DCP 成功结果已过期"};
        }
        return snapshot;
    } catch (const Json::exception&) {
        return CalculationError{CalculationErrorCode::kProtocol, "DCP 状态回执缺少有效字段"};
    }
}

std::variant<std::string, CalculationError> DcpJobClient::Download(const RemoteJobInfo& job,
                                                                   const ImplementationInfo& implementation,
                                                                   const JobSnapshot& snapshot,
                                                                   CalculationDeadline deadline)
{
    if (snapshot.resultBytes == 0 || snapshot.resultBytes > kMaxSectionMessageBytes ||
        snapshot.resultBytes > m_options.maxResultBytes) {
        return CalculationError{CalculationErrorCode::kCapacity, "DCP 单任务结果超过 SDK 读取预算"};
    }
    auto response = Call("GET", std::string(kJobsPath) + job.jobId + "/result", {}, {}, snapshot.resultBytes, deadline);
    if (const auto* failure = std::get_if<CalculationError>(&response)) {
        return *failure;
    }
    auto& reply = std::get<HttpReply>(response);
    if (reply.status != 200) {
        return HttpFailure(reply.status);
    }
    if (reply.body.size() != snapshot.resultBytes || !HeaderBytesMatch(reply.headers, reply.body.size()) ||
        Header(reply.headers, "Content-Type") != "application/x-protobuf" ||
        Header(reply.headers, "DCP-Plugin-Id") != implementation.pluginId ||
        Header(reply.headers, "DCP-Plugin-Version") != implementation.version ||
        Header(reply.headers, "DCP-Package-Digest") != implementation.packageDigest ||
        Header(reply.headers, "DCP-Operation") != kTlOperation ||
        Header(reply.headers, "DCP-Request-Id") != job.requestId ||
        Header(reply.headers, "DCP-Result-Schema") != kSectionResultSchema ||
        Header(reply.headers, "DCP-Result-Schema-Version") != "1" ||
        Header(reply.headers, "DCP-Plugin-Instance-Id") != snapshot.instanceId) {
        return CalculationError{CalculationErrorCode::kProtocol, "DCP 下载的长度、实例或业务合同与成功状态不一致"};
    }
    return std::move(reply.body);
}
}  // namespace dcp::acoustic
