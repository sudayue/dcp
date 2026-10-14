#include <chrono>
#include <cstddef>
#include <string>

#include <gtest/gtest.h>

#include "plugins/framework/execution/JsonInput.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;

void ExpectFailure(
    const std::string& input, std::size_t budget, const PluginExecutionContext& context, ExecutionCode code
)
{
    try {
        static_cast<void>(ParseJsonInput(input, budget, context));
        FAIL() << "预期输入解析失败";
    } catch (const JsonInputError& error) {
        EXPECT_EQ(error.code, code) << error.what();
    }
}

TEST(JsonInputTest, ParsesUnrelatedDomainArraysAndScalarsWithoutMutatingSource)
{
    const PluginExecutionContext context;
    const std::string original = "{\n\"inventory\": [true, null, \"中文\", 1.000000]}";
    const auto parsed = ParseJsonInput(original, 65536, context);
    EXPECT_EQ(parsed.value, nlohmann::json::parse(original));
    EXPECT_GT(parsed.reservedBytes, 0U);
    EXPECT_LE(parsed.reservedBytes, 65536U);
    EXPECT_EQ(original, "{\n\"inventory\": [true, null, \"中文\", 1.000000]}");
    EXPECT_EQ(ParseJsonInput("[1,2]", 65536, context).value, nlohmann::json::array({1, 2}));
    EXPECT_EQ(ParseJsonInput("3", 65536, context).value, 3);
}

TEST(JsonInputTest, RejectsMalformedOverBudgetStringsAndExcessiveNesting)
{
    const PluginExecutionContext context;
    ExpectFailure("{", 65536, context, ExecutionCode::kInvalidArgument);
    ExpectFailure("{} trailing", 65536, context, ExecutionCode::kInvalidArgument);
    ExpectFailure("[]", 0, context, ExecutionCode::kUnavailable);
    ExpectFailure("[0,0,0,0,0,0]", 512, context, ExecutionCode::kUnavailable);
    ExpectFailure("\"" + std::string(1000, 'x') + "\"", 512, context, ExecutionCode::kUnavailable);
    const std::string accepted = std::string(64, '[') + "0" + std::string(64, ']');
    EXPECT_NO_THROW(ParseJsonInput(accepted, 65536, context));
    ExpectFailure("[" + accepted + "]", 65536, context, ExecutionCode::kInvalidArgument);
}

TEST(JsonInputTest, ChecksCancellationAndDeadlineBeforeParsing)
{
    PluginExecutionContext context;
    context.stopRequested = [] { return true; };
    ExpectFailure("{", 65536, context, ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    ExpectFailure("{}", 65536, context, ExecutionCode::kTimeout);
}

TEST(JsonInputTest, ChecksCancellationDuringPreflightAndDomParsing)
{
    // 超过多个检查周期；改变停止查询响应，分别覆盖 SAX 和唯一 DOM 解析。
    const auto input = nlohmann::json::array_t(5000, 1);
    const auto body = nlohmann::json(input).dump();
    for (const std::size_t stopAt : {2U, 7U}) {
        std::size_t queries = 0;
        PluginExecutionContext context;
        context.stopRequested = [&] { return ++queries >= stopAt; };
        ExpectFailure(body, 4 * 1024 * 1024, context, ExecutionCode::kCancelled);
        EXPECT_EQ(queries, stopAt);
    }
}
}  // namespace
}  // namespace dcp::plugin
