#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "request/CalculationJson.h"

namespace dcp::acoustic_plugin {
using namespace dcp::acoustic;
namespace {
using Json = nlohmann::json;
Json Request()
{
    return {
        {"plan",
         {{"sourceFiles",
           {{"soundSpeedFilePath", "sp_1.nc"},
            {"bathymetryFilePath", "GEBCO_2022.nc"},
            {"sedimentFilePath", "SedimetData"}}},
          {"propagation",
           {{"acType", 0},
            {"calMonth", 12},
            {"directions", {90.0, 0.0, 90.0}},
            {"calRange", 5.0},
            {"rangeResolution", 0.5},
            {"depthResolution", 20.0}}},
          {"cases",
           {{{"longitude", 120.5},
             {"latitude", 20.5},
             {"frequency", 500.0},
             {"sonarDepth", 30.0},
             {"targetDepth", 40.0},
             {"calType", 3}}}}}},
        {"task",
         {{"AcousticParamsData",
           {{"modelCode", 14},
            {"attnUnit", "dB/lambda"},
            {"attn", "Thorp"},
            {"surfaceType", "vacuum"},
            {"bottomType", "halfspace"},
            {"anglesStart", -70},
            {"anglesEnd", 70},
            {"deltas", 0},
            {"anglesNumRays", 21},
            {"runType", "Incoherent"},
            {"beamType", "B"}}},
          {"acoustics", {{"dataOrigionType", 0}, {"arraymode", 0}, {"arrayangle", 0.0}}}}}
    };
}
TEST(CalculationJsonTest, PreservesPlanTaskOrderPathsAndOriginalSourceRoles)
{
    auto json = Request();
    auto first = json["plan"]["cases"][0];
    first["calType"] = 4;
    json["plan"]["cases"].push_back(first);
    first["calType"] = 5;
    json["plan"]["cases"].push_back(first);
    json["task"]["callerExtra"] = {{"unchanged", "原任务无关字段"}};
    auto decoded = DecodeCalculationRequest(json.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(decoded));
    const auto& input = std::get<AcousticInput>(decoded);
    EXPECT_EQ(input.Propagation().directions, (std::vector<double>{90.0, 0.0, 90.0}));
    EXPECT_EQ(input.Propagation().calMonth, 12U);
    EXPECT_EQ(input.SourceFiles().soundSpeedFilePath, "sp_1.nc");
    ASSERT_EQ(input.Cases().size(), 3U);
    EXPECT_EQ(input.Cases()[0].Sources()[0].sourceDepth, 40.0);
    for (std::size_t index = 1; index < 3; ++index) {
        EXPECT_EQ(input.Cases()[index].Index(), index);
        EXPECT_EQ(input.Cases()[index].Sources()[0].sourceRole, SourceRole::kReceive);
        EXPECT_EQ(input.Cases()[index].Sources()[1].sourceRole, SourceRole::kTransmit);
    }
    EXPECT_EQ(Json::parse(input.TaskJson()), json["task"]);
}
TEST(CalculationJsonTest, AcceptsExactSixteenMiBRequestAndRejectsOneExtraByte)
{
    auto bytes = Request().dump();
    bytes.resize(16 * 1024 * 1024, ' ');
    EXPECT_TRUE(std::holds_alternative<AcousticInput>(DecodeCalculationRequest(bytes)));
    bytes.push_back(' ');
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(bytes)));
}
TEST(CalculationJsonTest, OriginalTaskDefaultsNumericStringsAndUnusedFieldsMapOnce)
{
    auto json = Request();
    json["task"]["AcousticParamsData"]["anglesNumRays"] = "31";
    json["task"]["AcousticParamsData"]["anglesStart"] = "-70.25";
    json["task"]["AcousticParamsData"]["unrelatedFutureField"] = {1, 2, 3};
    auto decoded = DecodeCalculationRequest(json.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(decoded));
    const auto& settings = std::get<AcousticInput>(decoded).TaskParameters().solver.settings;
    EXPECT_EQ(settings.rayCount, 31U);
    EXPECT_EQ(settings.minLaunchAngle, -70.25 + 0.1);
    json["task"]["AcousticParamsData"].erase("beamType");
    decoded = DecodeCalculationRequest(json.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(decoded));
    EXPECT_EQ(std::get<AcousticInput>(decoded).TaskParameters().modelCode, 999U);
    EXPECT_EQ(std::get<AcousticInput>(decoded).TaskParameters().solver.settings.rayCount, 301U);
}
TEST(CalculationJsonTest, RejectsFlatRootMissingObjectsBadTypesAndIncompleteCases)
{
    auto json = Request();
    for (const auto* missing : {"plan", "task"}) {
        auto value = json;
        value.erase(missing);
        EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(value.dump())));
    }
    json["extraRoot"] = true;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest("{\"longitude\":120,\"frequency\":500}"))
    );
    json = Request();
    json["plan"]["cases"][0]["frequency"] = true;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["plan"]["cases"] = Json::array();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest("{invalid")));
}
TEST(CalculationJsonTest, DoesNotInventA64DirectionOr1024TaskParameterLimit)
{
    auto json = Request();
    json["plan"]["propagation"]["directions"] = std::vector<double>(513, 90.0);
    json["plan"]["cases"][0]["calType"] = 4;
    const auto decoded = DecodeCalculationRequest(json.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(decoded));
    EXPECT_EQ(std::get<AcousticInput>(decoded).Propagation().directions.size(), 513U);
    // 这里只核规范化；真实树/内存不足由会话与平台按资源失败表达。
}
}  // namespace
}  // namespace dcp::acoustic_plugin
