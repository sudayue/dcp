#ifndef DCP_TEST_SUPPORT_HTTP_CLIENT_H
#define DCP_TEST_SUPPORT_HTTP_CLIENT_H

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/http_method.h>

namespace dcp::test {

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

/** @brief 完整接收的 HTTP 响应，状态码包括正常的业务拒绝。 */
struct HttpResponse
{
    int statusCode = 0;
    std::string body;
    HttpHeaders headers;

    /** @brief 按不区分大小写的字段名取得响应头；缺失时返回空字符串。 */
    std::string HeaderValue(const std::string& name) const;
};

/**
 * @brief 一次 HTTP 调用的明确结果。
 * @details response 有值时 transportErrorCode 为 0，包含 HTTP 4xx/5xx；无值时错误码和说明表示传输失败。
 */
struct HttpCallResult
{
    std::optional<HttpResponse> response;
    int transportErrorCode = 0;
    std::string transportError;
};

/** @brief 使用原生 brpc HTTP 的测试客户端，每次请求使用短连接，禁止重试和 backup request。 */
class HttpClient final
{
public:
    /** @brief 初始化指定 HTTP 服务；Channel 初始化失败时抛出 std::runtime_error。 */
    HttpClient(const std::string& host, int port, int timeoutMs = 3000);

    /** @brief 完整发送正文并接收响应，HTTP 错误响应与连接错误分别返回。 */
    HttpCallResult Request(
        brpc::HttpMethod method, const std::string& path, const std::string& body = {},
        const std::string& contentType = {}, const HttpHeaders& headers = {}
    );

private:
    brpc::Channel m_channel;
};

}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_HTTP_CLIENT_H
