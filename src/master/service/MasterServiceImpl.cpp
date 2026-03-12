/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API。
 * brpc json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * @section master_service_impl_http_rpc HTTP/RPC 请求区分
 *
 * 通过 cntl->has_http_request() 判断请求来源：
 * - HTTP 请求：从 URI 路径或 Header 提取参数
 * - RPC 请求：从 protobuf 字段提取参数
 *
 * @section master_service_impl_error_mapping 错误码映射
 *
 * ErrorCodeToHttpStatus 函数将业务错误码映射到 HTTP 状态码：
 * - kOk -> 200 OK
 * - kInvalidArgument -> 400 Bad Request
 * - kNotFound -> 404 Not Found
 * - kConflict -> 409 Conflict
 * - kInternal -> 500 Internal Server Error
 * - kUnavailable -> 503 Service Unavailable
 * - kTimeout -> 408 Request Timeout
 */

#include "service/MasterServiceImpl.h"

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>

#include "service/MasterService.h"
#include "error/ErrorCode.h"
#include "id/IdGenerator.h"

namespace dcp {

namespace {

/**
 * @brief 检查字符串是否以指定前缀开头
 *
 * @param text 待检查字符串
 * @param prefix 前缀
 * @return true 以指定前缀开头，false 否
 */
bool StartsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

/**
 * @brief 去除字符串首尾的斜杠
 *
 * @param text 待处理字符串
 * @return 处理后的字符串
 */
std::string TrimSlash(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && text[begin] == '/') ++begin;
    std::size_t end = text.size();
    while (end > begin && text[end - 1] == '/') --end;
    return text.substr(begin, end - begin);
}

/**
 * @brief 将业务错误码映射到 HTTP 状态码
 *
 * 用于 HTTP 响应时设置正确的 HTTP 状态码。
 *
 * @param code 业务错误码
 * @return HTTP 状态码
 */
int ErrorCodeToHttpStatus(int code) {
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:            return brpc::HTTP_STATUS_OK;              // 200
        case ErrorCode::kInvalidArgument: return brpc::HTTP_STATUS_BAD_REQUEST;  // 400
        case ErrorCode::kNotFound:      return brpc::HTTP_STATUS_NOT_FOUND;       // 404
        case ErrorCode::kConflict:      return brpc::HTTP_STATUS_CONFLICT;        // 409
        case ErrorCode::kUnavailable:   return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE; // 503
        case ErrorCode::kTimeout:       return brpc::HTTP_STATUS_REQUEST_TIMEOUT; // 408
        case ErrorCode::kInternal:
        default:                        return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR; // 500
    }
}

}  // namespace

/**
 * @brief 构造函数
 *
 * 初始化 Master 核心服务和结果清理器。
 *
 * @param outputDir 结果文件输出目录
 * @param retentionHours 结果保留小时数
 * @param channelOpts 分发 Channel 配置
 */
MasterServiceImpl::MasterServiceImpl(
    const std::string& outputDir,
    int retentionHours,
    const DispatchChannelOptions* channelOpts)
    : m_masterService(std::make_unique<MasterService>(channelOpts)),
      m_resultCleanup(outputDir, retentionHours) {}

/**
 * @brief 提交作业
 *
 * 同时支持 HTTP POST 和 RPC 调用。
 *
 * 请求 ID 获取优先级：
 * 1. protobuf 字段 request_id（RPC 调用）
 * 2. HTTP Header X-Request-Id（HTTP 调用）
 *
 * @param controller RPC 控制器
 * @param request 提交作业请求
 * @param response 提交作业响应
 * @param done 完成回调
 */
void MasterServiceImpl::SubmitJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::SubmitJobRequest* request,
    dcp::v1::SubmitJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_masterService) {
        response->set_code(500);
        response->set_message("Master service not initialized");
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
    // requestId 为空时由 MasterService 内部生成

    // 调用核心服务
    m_masterService->SubmitJob(request->input_payload(), requestId, response);

    // HTTP 请求时设置响应状态码
    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

/**
 * @brief 查询作业
 *
 * 同时支持 HTTP GET 和 RPC 调用。
 *
 * HTTP GET 请求时，从 URI 路径提取 jobId：
 * GET /api/v1/jobs/{jobId}
 *
 * @param controller RPC 控制器
 * @param request 查询请求
 * @param response 查询响应
 * @param done 完成回调
 */
void MasterServiceImpl::QueryJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::QueryJobRequest* request,
    dcp::v1::QueryJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_masterService) {
        response->set_code(500);
        response->set_message("Master service not initialized");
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

    m_masterService->QueryJob(jobId, response);

    // HTTP 请求时设置响应状态码
    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

/**
 * @brief 取消作业
 *
 * @param controller RPC 控制器
 * @param request 取消请求
 * @param response 取消响应
 * @param done 完成回调
 */
void MasterServiceImpl::CancelJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::CancelJobRequest* request,
    dcp::v1::CancelJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_masterService) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }

    m_masterService->CancelJob(request->job_id(), request->reason(), response);

    // HTTP 请求时设置响应状态码
    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

/**
 * @brief 清理过期结果文件
 *
 * 根据保留时间删除过期的结果文件。
 *
 * @param controller RPC 控制器
 * @param request 清理请求
 * @param response 清理响应
 * @param done 完成回调
 */
void MasterServiceImpl::CleanupResults(
    google::protobuf::RpcController* controller,
    const dcp::v1::CleanupRequest* request,
    dcp::v1::CleanupResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    // 获取保留时间，如果请求中指定了则更新配置
    int retentionHours = request->retention_hours();
    if (retentionHours > 0) {
        m_resultCleanup.SetRetentionHours(retentionHours);
    } else {
        retentionHours = 24;  // 默认 24 小时
    }

    // 执行清理
    const int deletedCount = m_resultCleanup.Cleanup();
    const uint64_t totalSize = m_resultCleanup.GetTotalSize();

    // 填充响应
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

/**
 * @brief 注册 Worker
 *
 * 南向 RPC 接口，由 Worker 进程调用。
 *
 * @param controller RPC 控制器
 * @param request 注册请求
 * @param response 注册响应
 * @param done 完成回调
 */
void MasterServiceImpl::RegisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::RegisterWorkerRequest* request,
    dcp::v1::RegisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_masterService) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }
    m_masterService->RegisterWorker(*request, response);
}

/**
 * @brief Worker 心跳
 *
 * 南向 RPC 接口，由 Worker 进程定期调用。
 *
 * @param controller RPC 控制器
 * @param request 心跳请求
 * @param response 心跳响应
 * @param done 完成回调
 */
void MasterServiceImpl::Heartbeat(
    google::protobuf::RpcController* controller,
    const dcp::v1::HeartbeatRequest* request,
    dcp::v1::HeartbeatResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_masterService) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }
    m_masterService->Heartbeat(*request, response);
}

/**
 * @brief 注销 Worker
 *
 * 南向 RPC 接口，由 Worker 进程在退出时调用。
 *
 * @param controller RPC 控制器
 * @param request 注销请求
 * @param response 注销响应
 * @param done 完成回调
 */
void MasterServiceImpl::UnregisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::UnregisterWorkerRequest* request,
    dcp::v1::UnregisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_masterService) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }
    m_masterService->UnregisterWorker(*request, response);
}


}  // namespace dcp
