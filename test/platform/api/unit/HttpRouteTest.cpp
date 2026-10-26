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
};

TEST(HttpRouteTest, ResolvesEveryHttpV4ActionAndOwnsOnlyItsIdentifiers)
{
    const std::vector<RouteCase> cases{
        {"GET", "/api/dcp/v4/plugins", HttpAction::kListPlugins, {}},
        {"HEAD", "/api/dcp/v4/plugins", HttpAction::kListPlugins, {}},
        {"GET", "/api/dcp/v4/plugins/model.foo-1", HttpAction::kDescribePlugin, "model.foo-1"},
        {"HEAD", "/api/dcp/v4/plugins/dcp.acoustic", HttpAction::kDescribePlugin, "dcp.acoustic"},
        {"POST", "/api/dcp/v4/plugins/dcp.acoustic/calculate", HttpAction::kInvokePlugin, "dcp.acoustic"},
        {"GET", "/api/dcp/v4/metrics", HttpAction::kMetrics, {}},
        {"HEAD", "/api/dcp/v4/metrics", HttpAction::kMetrics, {}},
        {"GET", "/api/dcp/v4/status", HttpAction::kProbe, {}},
        {"HEAD", "/api/dcp/v4/status", HttpAction::kProbe, {}}
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.method + " " + item.path);
        const auto result = ResolveHttpRoute(item.method, item.path);
        ASSERT_TRUE(std::holds_alternative<HttpRoute>(result));
        const auto& route = std::get<HttpRoute>(result);
        EXPECT_EQ(route.action, item.action);
        EXPECT_EQ(route.pluginId, item.pluginId);
    }
}

TEST(HttpRouteTest, NormalizesAcousticAliasOnceAtTheBoundary)
{
    const auto detail = ResolveHttpRoute("GET", "/api/dcp/v4/plugins/acoustic");
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(detail));
    EXPECT_EQ(std::get<HttpRoute>(detail).pluginId, "dcp.acoustic");

    const auto submit = ResolveHttpRoute("POST", "/api/dcp/v4/plugins/acoustic/calculate");
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(submit));
    EXPECT_EQ(std::get<HttpRoute>(submit).pluginId, "dcp.acoustic");
}

TEST(HttpRouteTest, RejectsMethodsOnKnownPathsWithTheExistingAllowContract)
{
    const std::vector<std::pair<std::string, std::string>> cases{
        {"/api/dcp/v4/plugins", "GET, HEAD"},
        {"/api/dcp/v4/plugins/acoustic", "GET, HEAD"},
        {"/api/dcp/v4/plugins/acoustic/calculate", "POST"},
        {"/api/dcp/v4/metrics", "GET, HEAD"},
        {"/api/dcp/v4/status", "GET, HEAD"}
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
            EXPECT_EQ(static_cast<int>(error.code), 105);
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
        "/status",
        "/status/default_method",
        "/api/dcp/v4/status/default_method",
        "/api/dcp/v4/status/",
        "/api/dcp/v4/status/extra",
        "/dcp.api/default_method",
        "/dcp.status/default_method",
        "/status/",
        "/api/dcp/v4/metrics/",
        "/api/dcp/v4/plugins/",
        "/api/dcp/v4/plugins//operation",
        "/api/dcp/v4/plugins/acoustic/",
        "/api/dcp/v4/plugins/acoustic/solve_prepared_field",
        "/api/dcp/v4/plugins/model.foo/model.invoke",
        "/api/dcp/v4/plugins/acoustic/calculate/",
        "/api/dcp/v4/plugins/acoustic/calculate/extra",
        "/api/dcp/v4/plugins/acoustic/Calculate",
        "/api/dcp/v4/plugins/acoustic/%63alculate",
        "/api/dcp/v4/plugins/acoustic/solve_prepared_field/extra",
        "/api/dcp/v4/plugins/acoustic/../metrics",
        "/api/dcp/v4/plugins/acoustic/%73olve_prepared_field",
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
            EXPECT_EQ(static_cast<int>(error.code), 102);
            EXPECT_EQ(error.message, "接口路径不存在");
            EXPECT_TRUE(error.allow.empty());
        }
    }
}

TEST(HttpRouteTest, ExtractsPluginIdWithoutInventingANameGrammar)
{
    for (const auto* id : {"DCP.Model", "2model", "Acoustic", "1acoustic", "acoustic%2foperation"}) {
        const auto result = ResolveHttpRoute("GET", "/api/dcp/v4/plugins/" + std::string(id));
        ASSERT_TRUE(std::holds_alternative<HttpRoute>(result));
        EXPECT_EQ(std::get<HttpRoute>(result).pluginId, id);
    }
}

TEST(HttpRouteTest, ValidatesPluginIdentifierBoundaries)
{
    const auto maxIdentifier = "a" + std::string(127, 'b');
    const auto valid = ResolveHttpRoute("POST", "/api/dcp/v4/plugins/" + maxIdentifier + "/calculate");
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(valid));
    EXPECT_EQ(std::get<HttpRoute>(valid).pluginId, maxIdentifier);

    const std::vector<std::string> paths{
        "/api/dcp/v4/plugins/" + maxIdentifier + "b", "/api/dcp/v4/plugins/" + maxIdentifier + "b/calculate"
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
    std::string path = "/api/dcp/v4/plugins/model.foo/calculate";
    auto result = ResolveHttpRoute("POST", path);
    ASSERT_TRUE(std::holds_alternative<HttpRoute>(result));
    path.assign(path.size(), 'x');
    EXPECT_EQ(std::get<HttpRoute>(result).pluginId, "model.foo");
}

TEST(HttpRouteTest, RetiredJobPathsReturnNotFoundForEveryMethod)
{
    const auto job = "/api/dcp/v4/jobs/" + std::string(kJobId);
    for (const auto& path : {job, job + "/result", job + "/cancel"}) {
        for (const auto method : {"GET", "HEAD", "POST", "PUT", "DELETE", "OPTIONS"}) {
            SCOPED_TRACE(std::string(method) + " " + path);
            const auto result = ResolveHttpRoute(method, path);
            ASSERT_TRUE(std::holds_alternative<HttpRouteError>(result));
            const auto& error = std::get<HttpRouteError>(result);
            EXPECT_EQ(error.status, 404);
            EXPECT_EQ(static_cast<int>(error.code), 102);
            EXPECT_TRUE(error.allow.empty());
        }
    }
}
}  // namespace
