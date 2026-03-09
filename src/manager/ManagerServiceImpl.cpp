/**
 * @file ManagerServiceImpl.cpp
 * @brief Manager 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API。
 * brpc json2pb 自动完成 JSON 与 protobuf 的双向转换。
 */

#include "ManagerServiceImpl.h"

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

ManagerServiceImpl::ManagerServiceImpl(
    ManagerService* managerService,
    const std::string& outputDir,
    int retentionHours)
    : m_managerService(managerService),
      m_resultCleanup(outputDir, retentionHours) {}

void ManagerServiceImpl::SubmitJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::SubmitJobRequest* request,
    dcp::v1::SubmitJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }

    // 获取请求追踪 ID（优先级：proto 字段 > HTTP Header）
    std::string requestId;
    if (request->has_request_id() && !request->request_id().empty()) {
        // RPC 调用：从 proto 字段获取
        requestId = request->request_id();
    } else if (cntl->has_http_request()) {
        // HTTP 调用：从 Header 获取
        const std::string* header = cntl->http_request().GetHeader("X-Request-Id");
        if (header != nullptr && !header->empty()) {
            requestId = *header;
        }
    }
    // requestId 为空时由 ManagerService 内部生成

    m_managerService->SubmitJob(request->input_payload(), requestId, response);

    // HTTP 请求时设置响应状态码
    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

void ManagerServiceImpl::QueryJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::QueryJobRequest* request,
    dcp::v1::QueryJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }

    // 从 RESTful GET /api/v1/jobs/{jobId} 的 URI 路径提取 jobId（仅 HTTP）
    std::string jobId = request->job_id();
    if (cntl->has_http_request() && jobId.empty()) {
        const std::string path = cntl->http_request().uri().path();
        const std::string prefix = "/api/v1/jobs/";
        if (StartsWith(path, prefix)) {
            jobId = TrimSlash(path.substr(prefix.size()));
        }
    }

    m_managerService->QueryJob(jobId, response);

    // HTTP 请求时设置响应状态码
    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

void ManagerServiceImpl::CancelJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::CancelJobRequest* request,
    dcp::v1::CancelJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }

    m_managerService->CancelJob(request->job_id(), request->reason(), response);

    // HTTP 请求时设置响应状态码
    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

void ManagerServiceImpl::CleanupResults(
    google::protobuf::RpcController* controller,
    const dcp::v1::CleanupRequest* request,
    dcp::v1::CleanupResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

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

    // HTTP 请求时添加 request_id
    if (cntl->has_http_request()) {
        const std::string* header = cntl->http_request().GetHeader("X-Request-Id");
        if (header != nullptr && !header->empty()) {
            response->set_request_id(*header);
        }
    }
}

// ========== Worker 管理（南向 RPC）==========

void ManagerServiceImpl::RegisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::RegisterWorkerRequest* request,
    dcp::v1::RegisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->RegisterWorker(*request, response);
}

void ManagerServiceImpl::Heartbeat(
    google::protobuf::RpcController* controller,
    const dcp::v1::HeartbeatRequest* request,
    dcp::v1::HeartbeatResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->Heartbeat(*request, response);
}

void ManagerServiceImpl::UnregisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::UnregisterWorkerRequest* request,
    dcp::v1::UnregisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->UnregisterWorker(*request, response);
}

void ManagerServiceImpl::ReportResult(
    google::protobuf::RpcController* controller,
    const dcp::v1::ReportResultRequest* request,
    dcp::v1::ReportResultResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->ReportTaskResult(*request, response);
}

}  // namespace dcp
