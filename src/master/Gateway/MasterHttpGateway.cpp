#include "MasterHttpGateway.h"

#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <brpc/json2pb/json_to_pb.h>

#include "HttpJsonHelper.h"
#include "Job/JobManager.h"
#include "Job/JobModel.h"
#include "Log/Log.h"
#include "PayloadNormalizer.h"

namespace dcp {
namespace {

struct JobRouteTarget
{
    int catalogId = -1;
    std::string pluginId;
};

JobRouteTarget GetJobRouteTarget(const dcp::v1::JobRequest& request)
{
    switch (request.route_target_case()) {
        case dcp::v1::JobRequest::kId:
            return {request.id(), ""};
        case dcp::v1::JobRequest::kPluginId:
            return {-1, request.plugin_id()};
        case dcp::v1::JobRequest::ROUTE_TARGET_NOT_SET:
            return {};
    }
    return {};
}

int ErrorCodeToHttpStatus(int code)
{
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:
            return brpc::HTTP_STATUS_OK;
        case ErrorCode::kInvalidArgument:
            return brpc::HTTP_STATUS_BAD_REQUEST;
        case ErrorCode::kNotFound:
            return brpc::HTTP_STATUS_NOT_FOUND;
        case ErrorCode::kConflict:
            return brpc::HTTP_STATUS_CONFLICT;
        case ErrorCode::kUnavailable:
            return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE;
        case ErrorCode::kTimeout:
            return brpc::HTTP_STATUS_GATEWAY_TIMEOUT;
        case ErrorCode::kInternal:
        default:
            return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
}

void SetHttpStatus(brpc::Controller* controller, int code)
{
    if (controller != nullptr && controller->has_http_request()) {
        controller->http_response().set_status_code(ErrorCodeToHttpStatus(code));
    }
}

template <typename TResponse>
void WriteError(TResponse* response, brpc::Controller* controller, ErrorCode code, const std::string& message)
{
    response->set_code(static_cast<int>(code));
    response->set_message(message);
    SetHttpStatus(controller, response->code());
}

template <typename TRequest>
bool ParseHttpRequestBody(brpc::Controller* controller, TRequest* request)
{
    if (controller == nullptr || !controller->has_http_request()) {
        return true;
    }

    const std::string rawBody = controller->request_attachment().to_string();
    if (rawBody.empty()) {
        return true;
    }

    const std::string normalizedBody = NormalizeInputPayload(rawBody);
    std::string parseError;
    if (!json2pb::JsonToProtoMessage(normalizedBody, request, &parseError)) {
        WARNLOG("HTTP 请求体解析失败：%s", parseError.c_str());
        return false;
    }
    return true;
}

}  // namespace

MasterHttpGateway::MasterHttpGateway(JobManager& jobManager) : m_jobManager(jobManager) {}

void MasterHttpGateway::SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    dcp::v1::JobRequest parsedRequest;
    if (isHttp && !ParseHttpRequestBody(brpcController, &parsedRequest)) {
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    const JobRouteTarget routeTarget = GetJobRouteTarget(effectiveRequest);
    m_jobManager.SubmitJob(routeTarget.catalogId, routeTarget.pluginId, effectiveRequest.input_payload(), response);
    if (response->code() != 0) {
        SetHttpStatus(brpcController, response->code());
    }
}

void MasterHttpGateway::Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    dcp::v1::JobRequest parsedRequest;
    if (isHttp && !ParseHttpRequestBody(brpcController, &parsedRequest)) {
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    const JobRouteTarget routeTarget = GetJobRouteTarget(effectiveRequest);
    m_jobManager.Calculate(routeTarget.catalogId, routeTarget.pluginId, effectiveRequest.input_payload(), response);
    if (response->code() != 0) {
        SetHttpStatus(brpcController, response->code());
    }
    WriteHttpJsonResponse(brpcController, *response, {"result"});
}

void MasterHttpGateway::QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                                 dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    dcp::v1::QueryJobRequest parsedRequest;
    if (isHttp && !ParseHttpRequestBody(brpcController, &parsedRequest)) {
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    std::string jobId = effectiveRequest.job_id();
    if (jobId.empty() && isHttp) {
        const std::string* queryJobId = brpcController->http_request().uri().GetQuery("job_id");
        if (queryJobId != nullptr) {
            jobId = *queryJobId;
        }
    }
    m_jobManager.QueryJob(jobId, response);
    if (response->code() != 0) {
        SetHttpStatus(brpcController, response->code());
    }
    WriteHttpJsonResponse(brpcController, *response, {"result"});
}

void MasterHttpGateway::ListAlgorithms(google::protobuf::RpcController* controller,
                                       const dcp::v1::ListAlgorithmsRequest* request,
                                       dcp::v1::ListAlgorithmsResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard doneGuard(done);
    m_jobManager.ListAlgorithms(response);
}

void MasterHttpGateway::ListModels(google::protobuf::RpcController* controller,
                                   const dcp::v1::ListModelsRequest* request, dcp::v1::ListModelsResponse* response,
                                   google::protobuf::Closure* done)
{
    (void)request;
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    m_jobManager.ListModels(response);
    WriteHttpJsonResponse(brpcController, *response, {"models.model_info"});
}

}  // namespace dcp
