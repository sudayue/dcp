/**
 * @file ManagerHttpServiceImpl.cpp
 * @brief Manager 北向 HTTP 服务实现
 *
 * brpc json2pb 在 proto 使用真实消息类型（非 google.protobuf.Empty）时，
 * 自动完成 JSON 与 protobuf 的双向转换。处理器只需调用 ManagerService 并填充响应 proto。
 */

#include "ManagerHttpServiceImpl.h"

#include "brpc/closure_guard.h"
#include "brpc/controller.h"
#include "brpc/http_status_code.h"

#include "ManagerService.h"
#include "error/ErrorCode.h"
#include "id/IdGenerator.h"

namespace dcp {

namespace {

bool StartsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::string TrimSlash(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && text[begin] == '/') ++begin;
    std::size_t end = text.size();
    while (end > begin && text[end - 1] == '/') --end;
    return text.substr(begin, end - begin);
}

int ErrorCodeToHttpStatus(int code) {
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:            return brpc::HTTP_STATUS_OK;
        case ErrorCode::kInvalidArgument: return brpc::HTTP_STATUS_BAD_REQUEST;
        case ErrorCode::kNotFound:      return brpc::HTTP_STATUS_NOT_FOUND;
        case ErrorCode::kConflict:      return brpc::HTTP_STATUS_CONFLICT;
        case ErrorCode::kUnavailable:   return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE;
        case ErrorCode::kTimeout:       return brpc::HTTP_STATUS_REQUEST_TIMEOUT;
        case ErrorCode::kInternal:
        default:                        return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
}

}  // namespace

ManagerHttpServiceImpl::ManagerHttpServiceImpl(
    ManagerService* managerService,
    const std::string& outputDir,
    int retentionHours)
    : m_managerService(managerService),
      m_resultCleanup(outputDir, retentionHours) {}

void ManagerHttpServiceImpl::SubmitJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::HttpSubmitJobRequest* request,
    dcp::v1::HttpSubmitJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);
    const std::string requestId = ResolveRequestId(*cntl);

    dcp::v1::SubmitJobResponse result;
    m_managerService->SubmitJob(request->input_payload(), requestId, &result);

    response->set_code(result.code());
    response->set_message(result.message());
    response->set_request_id(requestId);
    response->mutable_data()->set_job_id(result.job_id());
    response->mutable_data()->set_status(result.status());

    if (result.code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(result.code()));
    }
}

void ManagerHttpServiceImpl::QueryJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::QueryJobRequest* request,
    dcp::v1::HttpQueryJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);
    const std::string requestId = ResolveRequestId(*cntl);

    // 从 RESTful GET /api/v1/jobs/{jobId} 的 URI 路径提取 jobId
    std::string jobId = request->job_id();
    if (jobId.empty()) {
        const std::string path = cntl->http_request().uri().path();
        const std::string prefix = "/api/v1/jobs/";
        if (StartsWith(path, prefix)) {
            jobId = TrimSlash(path.substr(prefix.size()));
        }
    }

    dcp::v1::QueryJobResponse result;
    m_managerService->QueryJob(jobId, &result);

    response->set_code(result.code());
    response->set_message(result.message());
    response->set_request_id(requestId);

    if (result.code() == 0) {
        auto* data = response->mutable_data();
        data->set_job_id(result.job_id());
        data->set_status(result.status());
        data->set_progress(result.progress());
        data->set_task_total(result.task_total());
        data->set_task_success(result.task_success());
        data->set_task_failed(result.task_failed());
        data->set_result_ref(result.result_ref());
    } else {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(result.code()));
    }
}

void ManagerHttpServiceImpl::CancelJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::HttpCancelJobRequest* request,
    dcp::v1::HttpCancelJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);
    const std::string requestId = ResolveRequestId(*cntl);

    dcp::v1::CancelJobResponse result;
    m_managerService->CancelJob(request->job_id(), request->reason(), &result);

    response->set_code(result.code());
    response->set_message(result.message());
    response->set_request_id(requestId);
    response->mutable_data()->set_accepted(result.accepted());
    response->mutable_data()->set_canceled_task_count(result.canceled_task_count());
    response->mutable_data()->set_running_task_count(result.running_task_count());

    if (result.code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(result.code()));
    }
}

void ManagerHttpServiceImpl::CleanupResults(
    google::protobuf::RpcController* controller,
    const dcp::v1::CleanupRequest* request,
    dcp::v1::CleanupResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);
    const std::string requestId = ResolveRequestId(*cntl);

    int retentionHours = request->retention_hours();
    if (retentionHours > 0) {
        m_resultCleanup.SetRetentionHours(retentionHours);
    } else {
        retentionHours = 24;
    }

    const int deletedCount = m_resultCleanup.Cleanup();
    const uint64_t totalSize = m_resultCleanup.GetTotalSize();

    response->set_success(true);
    response->set_deleted_count(deletedCount);
    response->set_total_size_bytes(totalSize);
    response->set_retention_hours(retentionHours);
    response->set_request_id(requestId);
}

std::string ManagerHttpServiceImpl::ResolveRequestId(const brpc::Controller& controller) const {
    const std::string* header = controller.http_request().GetHeader("X-Request-Id");
    if (header != nullptr && !header->empty()) {
        return *header;
    }
    return GenerateRequestId("http");
}

}  // namespace dcp
