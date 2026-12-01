#include <chrono>
#include <cstddef>
#include <string>

#include <gtest/gtest.h>

#include "plugins/framework/api/PluginContextPorts.h"
#include "plugins/framework/input/JsonInput.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;

void ExpectFailure(const std::string& input, const PluginExecutionContext& context, ExecutionCode code)
{
    try {
        static_cast<void>(ParseJsonInput(input, context));
        FAIL() << "预期输入解析失败";
    } catch (const JsonInputError& error) {
        EXPECT_EQ(error.code, code) << error.what();
    }
}

TEST(JsonInputTest, ParsesUnrelatedDomainArraysAndScalarsWithoutMutatingSource)
{
    const PluginExecutionContext context;
    const std::string original = "{\n\"inventory\": [true, null, \"中文\", 1.000000]}";
    const auto parsed = ParseJsonInput(original, context);
    EXPECT_EQ(parsed, nlohmann::json::parse(original));
    EXPECT_EQ(original, "{\n\"inventory\": [true, null, \"中文\", 1.000000]}");
    EXPECT_EQ(ParseJsonInput("[1,2]", context), nlohmann::json::array({1, 2}));
    EXPECT_EQ(ParseJsonInput("3", context), 3);
}

TEST(JsonInputTest, RejectsMalformedInputAndExcessiveNesting)
{
    const PluginExecutionContext context;
    ExpectFailure("{", context, ExecutionCode::kInvalidArgument);
    ExpectFailure("{} trailing", context, ExecutionCode::kInvalidArgument);
    const std::string accepted = std::string(64, '[') + "0" + std::string(64, ']');
    EXPECT_NO_THROW(ParseJsonInput(accepted, context));
    ExpectFailure("[" + accepted + "]", context, ExecutionCode::kInvalidArgument);
}

TEST(JsonInputTest, ChecksCancellationAndDeadlineBeforeParsing)
{
    PluginContextPorts ports;
    ports.stopRequested = [] { return true; };
    auto context = ports.Bind();
    ExpectFailure("{", context, ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    ExpectFailure("{}", context, ExecutionCode::kTimeout);
}

TEST(JsonInputTest, ChecksCancellationDuringParsing)
{
    // 超过多个检查周期；改变停止查询响应，覆盖解析中途的取消。
    const auto input = nlohmann::json::array_t(5000, 1);
    const auto body = nlohmann::json(input).dump();
    for (const std::size_t stopAt : {2U, 4U}) {
        std::size_t queries = 0;
        PluginContextPorts ports;
        ports.stopRequested = [&] { return ++queries >= stopAt; };
        auto context = ports.Bind();
        ExpectFailure(body, context, ExecutionCode::kCancelled);
        EXPECT_EQ(queries, stopAt);
    }
}
}  // namespace
}  // namespace dcp::plugin
