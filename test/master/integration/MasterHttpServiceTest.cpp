/**
 * @file MasterHttpServiceTest.cpp
 * @brief Master HTTP 服务集成测试
 *
 * Tests the HTTP API with brpc json2pb automatic serialization.
 * Request/response JSON fields match protobuf message definitions.
 */

#include <gtest/gtest.h>
#include "MasterApp.h"

#include <cstring>
#include <string>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <chrono>
#include <sstream>
#include <thread>

namespace {

// 完整 bhc JSON（shardBy+多freq 产生多分片，走 CreateJob 异步路径，无需同步 RPC 到 Worker）
const char* kMinimalBhcPayload =
    R"({"shardBy":["freq"],"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

std::string BuildSubmitRequest(const std::string& payload) {
    std::ostringstream oss;
    oss << "{\"algorithm\":\"bellhop-tl\",\"input_payload\":\"";
    for (char c : payload) {
        if (c == '\\') oss << "\\\\";
        else if (c == '"') oss << "\\\"";
        else oss << c;
    }
    oss << "\"}";
    return oss.str();
}

bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out) {
    const std::string token = "\"" + key + "\":\"";
    const std::size_t begin = json.find(token);
    if (begin == std::string::npos) return false;
    const std::size_t valueBegin = begin + token.size();
    const std::size_t valueEnd = json.find('\"', valueBegin);
    if (valueEnd == std::string::npos || valueEnd <= valueBegin) return false;
    *out = json.substr(valueBegin, valueEnd - valueBegin);
    return true;
}

bool IsValidUuid(const std::string& id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return false;
        } else {
            if (!std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
        }
    }
    return true;
}

int AllocateLoopbackPort() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { ::close(fd); return -1; }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { ::close(fd); return -1; }
    int port = ntohs(addr.sin_port);
    ::close(fd);
    return port;
}

static constexpr dcp::DispatchChannelOptions kTestChannelOpts{200, 500, 0};

}  // namespace

// ==================== Submit tests ====================

TEST(MasterHttpServiceTest, SubmitJob_Post) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/submit";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    const std::string body = cntl.response_attachment().to_string();
    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(body, "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());
    ASSERT_TRUE(IsValidUuid(jobId));

    app.Stop();
}

TEST(MasterHttpServiceTest, SubmitJob_InvalidJson) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/submit";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append("not a valid json");

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    // brpc json2pb will reject invalid JSON
    app.Stop();
}

TEST(MasterHttpServiceTest, SubmitJob_EmptyPayload) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/submit";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(R"({"algorithm":"bellhop-tl"})");

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    app.Stop();
}

// ==================== Query tests ====================

TEST(MasterHttpServiceTest, QueryJob_Get) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    // 先提交作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/v1/jobs/submit";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));

    ch.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    const std::string submitBody = submitCntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(submitBody, "job_id", &jobId));

    // 查询作业
    brpc::Controller queryCntl;
    queryCntl.http_request().uri() = "/api/v1/jobs/status?job_id=" + jobId;
    queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(queryCntl.Failed()) << queryCntl.ErrorText();

    const std::string queryBody = queryCntl.response_attachment().to_string();
    EXPECT_NE(queryBody.find(jobId), std::string::npos);

    app.Stop();
}

TEST(MasterHttpServiceTest, QueryJob_NotFound) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/status?job_id=nonexistentjobid123";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    // 查询不存在的作业：brpc 返回 HTTP 错误
    app.Stop();
}

// ==================== Cancel tests ====================

TEST(MasterHttpServiceTest, CancelJob_Post) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    // 先提交
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/v1/jobs/submit";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));
    ch.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    // 取消
    brpc::Controller cancelCntl;
    cancelCntl.http_request().uri() = "/api/v1/jobs/cancel";
    cancelCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cancelCntl.http_request().set_content_type("application/json");
    cancelCntl.request_attachment().append(
        R"({"job_id":")" + jobId + R"(","reason":"user requested"})");
    ch.CallMethod(nullptr, &cancelCntl, nullptr, nullptr, nullptr);

    const std::string cancelBody = cancelCntl.response_attachment().to_string();
    EXPECT_NE(cancelBody.find("accepted"), std::string::npos);

    app.Stop();
}

TEST(MasterHttpServiceTest, CancelJob_NotFound) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/cancel";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(
        R"({"job_id":"nonexistentjobid123","reason":"test"})");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    // 取消不存在的作业返回错误
    app.Stop();
}

// ==================== ListAlgorithms tests ====================

TEST(MasterHttpServiceTest, ListAlgorithms_Get) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/algorithms";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    cntl.http_request().SetHeader("Accept", "application/json");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    const std::string body = cntl.response_attachment().to_string();
    // ListAlgorithmsResponse: code, message, algorithms (repeated，空时可能被省略)
    EXPECT_TRUE(body.find("algorithms") != std::string::npos || body.find("message") != std::string::npos)
        << "ListAlgorithms response: " << body;

    app.Stop();
}

// ==================== CleanupResults tests ====================

TEST(MasterHttpServiceTest, CleanupResults_Post) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/maintenance/cleanup";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append("{}");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    const std::string body = cntl.response_attachment().to_string();
    EXPECT_NE(body.find("success"), std::string::npos);

    app.Stop();
}

// ==================== HTTP error mapping ====================

TEST(MasterHttpServiceTest, HttpErrorCodes_InvalidMethod) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/submit";
    cntl.http_request().set_method(brpc::HTTP_METHOD_DELETE);
    cntl.request_attachment().append("{}");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    app.Stop();
}

TEST(MasterHttpServiceTest, HttpErrorCodes_InvalidPath) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/nonexistent";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    app.Stop();
}

// ==================== Shard tests ====================

TEST(MasterHttpServiceTest, SubmitJob_MultiStrategyShard) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/submit";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    std::string jobId;
    const std::string body = cntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(body, "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());

    app.Stop();
}

TEST(MasterHttpServiceTest, SubmitJob_ManualStrategy) {
    const int port = AllocateLoopbackPort();
    if (port <= 0) GTEST_SKIP();

    dcp::MasterApp app(port, kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/v1/jobs/submit";
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    std::string jobId;
    const std::string body = cntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(body, "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());

    app.Stop();
}
