#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "api/HttpRoute.h"

namespace {
using dcp::HttpAction;
using dcp::HttpRoute;
using dcp::HttpRouteError;
using dcp::ResolveHttpRoute;

constexpr std::string_view kJobId = "12345678-1234-4234-8234-123456789abc";

struct RouteCase
{
    std::string method;
    std::string path;
    HttpAction action;
    std::string pluginId;
    std::string operation;
    std::string jobId;
};

TEST(HttpRouteTest, ResolvesEveryHttpV4ActionAndOwnsOnlyItsIdentifiers)
{
    const auto jobs = "/api/dcp/v4/jobs/" + std::string(kJobId);
    const std::vector<RouteCase> cases{
        {"GET", "/api/dcp/v4/plugins", HttpAction::kListPlugins, {}, {}, {}},
        {"HEAD", "/api/dcp/v4/plugins", HttpAction::kListPlugins, {}, {}, {}},
        {"GET", "/api/dcp/v4/plugins/model.foo-1", HttpAction::kDescribePlugin, "model.foo-1", {}, {}},
        {"HEAD", "/api/dcp/v4/plugins/dcp.acoustic", HttpAction::kDescribePlugin, "dcp.acoustic", {}, {}},
        {"POST",
         "/api/dcp/v4/plugins/dcp.acoustic/solve_prepared_field",
         HttpAction::kSubmitJob,
         "dcp.acoustic",
         "solve_prepared_field",
         {}},
        {"GET", jobs, HttpAction::kQueryJob, {}, {}, std::string(kJobId)},
        {"HEAD", jobs, HttpAction::kQueryJob, {}, {}, std::string(kJobId)},
        {"POST", jobs + "/cancel", HttpAction::kCancelJob, {}, {}, std::string(kJobId)},
        {"GET", jobs + "/result", HttpAction::kDownloadResult, {}, {}, std::string(kJobId)},
        {"HEAD", jobs + "/result", HttpAction::kDownloadResult, {}, {}, std::string(kJobId)},
        {"GET", "/api/dcp/v4/metrics", HttpAction::kMetrics, {}, {}, {}},
        {"HEAD", "/api/dcp/v4/metrics", HttpAction::kMetrics, {}, {}, {}},
        {"GET", "/status", HttpAction::kProbe, {}, {}, {}},
        {"HEAD", "/status", HttpAction::kProbe, {}, {}, {}}
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.method + " " + item.path);
        const auto result = ResolveHttpRoute(item.method, item.path);
        ASSERT_TRUE(std::holds_alternative<HttpRoute>(result));
        const auto& route = std::get<HttpRoute>(result);
        EXPECT_EQ(route.action, item.action);
        EXPECT_EQ(route.pluginId, item.pluginId);
        EXPECT_EQ(route.operation, item.operation);
        EXPECT_EQ(route.jobId, item.jobId);
    }
}

TEST(HttpRouteTest, NormalizesAcousticAliasOnceAtTheBoundary)
{
    const auto detail = ResolveHttpRoute("GET", "/api/dcp/v4/plugins/acoustic");
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(detail));
    EXPECT_EQ(std::get<HttpRoute>(detail).pluginId, "dcp.acoustic");

    const auto submit = ResolveHttpRoute("POST", "/api/dcp/v4/plugins/acoustic/solve_prepared_field");
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(submit));
    EXPECT_EQ(std::get<HttpRoute>(submit).pluginId, "dcp.acoustic");
    EXPECT_EQ(std::get<HttpRoute>(submit).operation, "solve_prepared_field");
}

TEST(HttpRouteTest, RejectsMethodsOnKnownPathsWithTheExistingAllowContract)
{
    const auto jobs = "/api/dcp/v4/jobs/" + std::string(kJobId);
    const std::vector<std::pair<std::string, std::string>> cases{
        {"/api/dcp/v4/plugins", "GET, HEAD"},
        {"/api/dcp/v4/plugins/acoustic", "GET, HEAD"},
        {"/api/dcp/v4/plugins/acoustic/solve_prepared_field", "POST"},
        {jobs, "GET, HEAD"},
        {jobs + "/cancel", "POST"},
        {jobs + "/result", "GET, HEAD"},
        {"/api/dcp/v4/metrics", "GET, HEAD"},
        {"/status", "GET, HEAD"}
    };
    const std::array<std::string_view, 8> methods{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS", "get"};
    for (const auto& [path, allow] : cases) {
        for (const auto method : methods) {
            if ((allow == "POST" && method == "POST") ||
                (allow == "GET, HEAD" && (method == "GET" || method == "HEAD"))) {
                continue;
            }
            SCOPED_TRACE(std::string(method) + " " + path);
            const auto result = ResolveHttpRoute(method, path);
            ASSERT_TRUE(std::holds_alternative<HttpRouteError>(result));
            const auto& error = std::get<HttpRouteError>(result);
            EXPECT_EQ(error.status, 405);
            EXPECT_EQ(error.code, "method_not_allowed");
            EXPECT_EQ(error.message, "该接口不支持此 HTTP 方法");
            EXPECT_EQ(error.allow, allow);
        }
    }
}

TEST(HttpRouteTest, RequiresCompletePathsAndDoesNotDecodeOrNormalizeThem)
{
    const auto jobs = "/api/dcp/v4/jobs/" + std::string(kJobId);
    const std::vector<std::string> paths{
        "",
        "/",
        "/api",
        "/api/dcp/v4",
        "/api/dcp/v3/plugins",
        "/api/dcp/v40/plugins",
        "/api/default_method",
        "/status/default_method",
        "/dcp.api/default_method",
        "/dcp.status/default_method",
        "/status/",
        "/api/dcp/v4/metrics/",
        "/api/dcp/v4/plugins/",
        "/api/dcp/v4/plugins//operation",
        "/api/dcp/v4/plugins/Acoustic",
        "/api/dcp/v4/plugins/1acoustic",
        "/api/dcp/v4/plugins/acoustic/",
        "/api/dcp/v4/plugins/acoustic/solve_prepared_field/extra",
        "/api/dcp/v4/plugins/acoustic/../metrics",
        "/api/dcp/v4/plugins/acoustic/%73olve_prepared_field",
        "/api/dcp/v4/plugins/acoustic%2foperation",
        "/api//dcp/v4/plugins",
        "/api/dcp/v4/jobs/",
        "/api/dcp/v4/jobs/not-a-job",
        jobs + "/",
        jobs + "/cancel/extra",
        jobs + "/result/extra",
        jobs + "/other",
        jobs + "/cancel/result"
    };
    for (const auto& path : paths) {
        for (const auto method : {"GET", "POST"}) {
            SCOPED_TRACE(std::string(method) + " " + path);
            const auto result = ResolveHttpRoute(method, path);
            ASSERT_TRUE(std::holds_alternative<HttpRouteError>(result));
            const auto& error = std::get<HttpRouteError>(result);
            EXPECT_EQ(error.status, 404);
            EXPECT_EQ(error.code, "not_found");
            EXPECT_EQ(error.message, "接口路径不存在");
            EXPECT_TRUE(error.allow.empty());
        }
    }
}

TEST(HttpRouteTest, ValidatesIdentifierAndCanonicalUuidBoundaries)
{
    const auto maxIdentifier = "a" + std::string(127, 'b');
    const auto valid = ResolveHttpRoute("POST", "/api/dcp/v4/plugins/" + maxIdentifier + "/" + maxIdentifier);
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(valid));
    EXPECT_EQ(std::get<HttpRoute>(valid).pluginId, maxIdentifier);
    EXPECT_EQ(std::get<HttpRoute>(valid).operation, maxIdentifier);

    const std::vector<std::string> paths{
        "/api/dcp/v4/plugins/" + maxIdentifier + "b",
        "/api/dcp/v4/plugins/acoustic/" + maxIdentifier + "b",
        "/api/dcp/v4/jobs/12345678-1234-1234-8234-123456789abc",
        "/api/dcp/v4/jobs/12345678-1234-4234-7234-123456789abc",
        "/api/dcp/v4/jobs/12345678-1234-4234-8234-123456789ABC",
        "/api/dcp/v4/jobs/12345678123442348234123456789abc"
    };
    for (const auto& path : paths) {
        SCOPED_TRACE(path);
        const auto result = ResolveHttpRoute("GET", path);
        ASSERT_TRUE(std::holds_alternative<HttpRouteError>(result));
        EXPECT_EQ(std::get<HttpRouteError>(result).status, 404);
    }
}

TEST(HttpRouteTest, ParsedIdentifiersRemainValidAfterTheSourcePathChanges)
{
    std::string path = "/api/dcp/v4/plugins/model.foo/solve";
    auto result = ResolveHttpRoute("POST", path);
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(result));
    path.assign(path.size(), 'x');
    EXPECT_EQ(std::get<HttpRoute>(result).pluginId, "model.foo");
    EXPECT_EQ(std::get<HttpRoute>(result).operation, "solve");

    path = "/api/dcp/v4/jobs/" + std::string(kJobId) + "/result";
    result = ResolveHttpRoute("HEAD", path);
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(result));
    path.clear();
    EXPECT_EQ(std::get<HttpRoute>(result).jobId, kJobId);
}
}  // namespace
