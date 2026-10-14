#include "HttpClient.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#include <brpc/controller.h>
#include <brpc/errno.pb.h>

namespace dcp::test {

std::string HttpResponse::HeaderValue(const std::string& name) const
{
    const auto sameName = [&name](const auto& field) {
        return field.first.size() == name.size() &&
               std::equal(
                   field.first.begin(), field.first.end(), name.begin(),
                   [](unsigned char left, unsigned char right) { return std::tolower(left) == std::tolower(right); }
               );
    };
    const auto found = std::find_if(headers.begin(), headers.end(), sameName);
    if (found == headers.end()) {
        return {};
    }
    return found->second;
}

HttpClient::HttpClient(const std::string& host, int port, int timeoutMs)
{
    brpc::ChannelOptions options;
    options.protocol = brpc::PROTOCOL_HTTP;
    options.connection_type = brpc::CONNECTION_TYPE_SHORT;
    options.timeout_ms = timeoutMs;
    options.max_retry = 0;
    options.backup_request_ms = -1;
    const auto endpoint = host + ":" + std::to_string(port);
    if (m_channel.Init(endpoint.c_str(), &options) != 0) {
        throw std::runtime_error("HTTP 测试 Channel 初始化失败：" + endpoint);
    }
}

HttpCallResult HttpClient::Request(
    brpc::HttpMethod method, const std::string& path, const std::string& body, const std::string& contentType,
    const HttpHeaders& headers
)
{
    brpc::Controller controller;
    controller.set_max_retry(0);
    controller.set_backup_request_ms(-1);
    controller.http_request().set_method(method);
    controller.http_request().uri() = path;
    if (!contentType.empty()) {
        controller.http_request().set_content_type(contentType);
    }
    for (const auto& [name, value] : headers) {
        controller.http_request().SetHeader(name, value);
    }
    controller.request_attachment().append(body);
    m_channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);
    if (controller.Failed() && controller.ErrorCode() != brpc::EHTTP) {
        return {std::nullopt, controller.ErrorCode(), controller.ErrorText()};
    }
    HttpResponse response;
    response.statusCode = controller.http_response().status_code();
    response.body = controller.response_attachment().to_string();
    const auto& header = controller.http_response();
    for (auto field = header.HeaderBegin(); field != header.HeaderEnd(); ++field) {
        response.headers.emplace_back(field->first, field->second);
    }
    if (!header.content_type().empty()) {
        response.headers.emplace_back("Content-Type", header.content_type());
    }
    return {std::move(response), 0, {}};
}

}  // namespace dcp::test
