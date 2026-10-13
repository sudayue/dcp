#include <limits>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "request/AcousticInput.h"
namespace dcp::acoustic_plugin {
namespace {
using Json = nlohmann::json;
Json Plan(int type = 4, int model = 0)
{
    return {
        {"sourceFiles",
         {{"bathymetryFilePath", "GEBCO_2022.nc"}, {"soundSpeedFilePath", "sp_1.nc"}, {"sedimentFilePath", "unused"}}},
        {"propagation",
         {{"acType", model},
          {"calMonth", 1},
          {"directions", {90.0, 0.0, 90.0}},
          {"calRange", 5.0},
          {"rangeResolution", 0.1},
          {"depthResolution", 10.0}}},
        {"cases", Json::array(
                      {{{"longitude", 120.5},
                        {"latitude", 20.5},
                        {"frequency", 1000.0},
                        {"sonarDepth", 30.0},
                        {"targetDepth", 50.0},
                        {"calType", type}}}
                  )}
    };
}
Json Task()
{
    return {
        {"AcousticParamsData",
         {{"modelCode", 14},
          {"attnUnit", "dB/lambda"},
          {"attn", "Thorp"},
          {"surfaceType", "vacuum"},
          {"bottomType", "halfspace"},
          {"anglesStart", -30.0},
          {"anglesEnd", 30.0},
          {"deltas", 0.0},
          {"anglesNumRays", 91},
          {"runType", "Incoherent"},
          {"beamType", "B"}}},
        {"acoustics", {{"dataOrigionType", 0}, {"arraymode", 0}, {"arrayangle", 0.0}}}
    };
}
TEST(AcousticInputTest, KeepsOriginalOrderDepthsAndTaskWithoutFlatDefaultChanges)
{
    auto task = Task();
    task["unused"] = {{"arbitrary", "retained"}};
    auto created = AcousticInput::Create(Plan().dump(), task.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
    const auto& input = std::get<AcousticInput>(created);
    EXPECT_EQ(input.TaskJson(), task.dump());
    EXPECT_EQ(input.Propagation().directions, (std::vector<double>{90.0, 0.0, 90.0}));
    ASSERT_EQ(input.Cases().size(), 1U);
    const auto& value = input.Cases().front();
    const auto roles = value.Sources();
    ASSERT_EQ(roles.size(), 2U);
    EXPECT_EQ(roles[0].sourceRole, acoustic::SourceRole::kReceive);
    EXPECT_EQ(roles[0].sourceDepth, 50.0);
    EXPECT_EQ(roles[1].sourceRole, acoustic::SourceRole::kTransmit);
    EXPECT_EQ(roles[1].sourceDepth, 30.0);
    EXPECT_EQ(input.TaskParameters().solver.settings.rayCount, 91U);
    // 公共纯值旧缺省和flat.v1缺失字段语义仍是None/G/1001，不因原入口组缺省更换。
    EXPECT_EQ(acoustic::SolverParameters{}.absorptionModel, acoustic::AbsorptionModel::kNone);
    EXPECT_EQ(acoustic::SolverParameters{}.settings.rayCount, 1001U);
}
TEST(AcousticInputTest, TaskAbsorptionRetainsOriginalThorpDefaultWithoutChangingPureValueDefault)
{
    for (const auto* absorption : {"Thorp", "None", "unknown"}) {
        auto task = Task();
        task["AcousticParamsData"]["attn"] = absorption;
        auto created = AcousticInput::Create(Plan().dump(), task.dump());
        ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
        EXPECT_EQ(
            std::get<AcousticInput>(created).TaskParameters().solver.absorptionModel, acoustic::AbsorptionModel::kThorp
        ) << absorption;
    }

    auto task = Task();
    task["AcousticParamsData"]["attn"] = "Franc_Garr";
    auto created = AcousticInput::Create(Plan().dump(), task.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
    EXPECT_EQ(
        std::get<AcousticInput>(created).TaskParameters().solver.absorptionModel,
        acoustic::AbsorptionModel::kFrancoisGarrison
    );

    // 无附加吸收仍是纯物理值合同和 flat.v1 的缺省，完整原任务入口单独遵循原初始化。
    EXPECT_EQ(acoustic::SolverParameters{}.absorptionModel, acoustic::AbsorptionModel::kNone);
}
TEST(AcousticInputTest, MissingNecessaryLastPathResetsWholeGroupButEarlyBadDataFails)
{
    auto task = Task();
    task["AcousticParamsData"].erase("beamType");
    auto created = AcousticInput::Create(Plan().dump(), task.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
    const auto& params = std::get<AcousticInput>(created).TaskParameters();
    EXPECT_EQ(params.modelCode, 999U);
    EXPECT_EQ(params.solver.settings.rayCount, 301U);
    EXPECT_EQ(params.solver.settings.minLaunchAngle, -89.0 + 0.1);
    EXPECT_EQ(params.solver.settings.maxLaunchAngle, 89.0 - 0.1);
    EXPECT_EQ(params.solver.settings.beamType, acoustic::BeamType::kGaussianCartesian);
    task["AcousticParamsData"]["anglesStart"] = "bad";
    EXPECT_TRUE(std::holds_alternative<acoustic::InputFailure>(AcousticInput::Create(Plan().dump(), task.dump())));
}
TEST(AcousticInputTest, OriginalDefaultedGettersUseIndividualFallbackAndMissingOriginRetainsInitialArray)
{
    auto task = Task();
    task["AcousticParamsData"]["modelCode"] = "bad";
    task["acoustics"]["arraymode"] = "bad";
    task["acoustics"]["arrayangle"] = "bad";
    auto created = AcousticInput::Create(Plan().dump(), task.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
    EXPECT_EQ(std::get<AcousticInput>(created).TaskParameters().modelCode, 14U);
    EXPECT_EQ(std::get<AcousticInput>(created).TaskParameters().arrayMode, 0U);
    EXPECT_EQ(std::get<AcousticInput>(created).TaskParameters().arrayAngle, 0.0);
    task["acoustics"].erase("dataOrigionType");
    task["acoustics"]["arraymode"] = 2;
    created = AcousticInput::Create(Plan().dump(), task.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
    EXPECT_EQ(std::get<AcousticInput>(created).TaskParameters().dataOriginType, -1);
    EXPECT_EQ(std::get<AcousticInput>(created).TaskParameters().arrayMode, 0U);
}
TEST(AcousticInputTest, NumericStringsObservationUnitsAndArrayCountsMapOnce)
{
    for (int mode : {1, 2}) {
        auto task = Task();
        task["AcousticParamsData"]["anglesNumRays"] = "301";
        task["acoustics"] = {{"dataOrigionType", "7"}, {"arraymode", std::to_string(mode)}, {"arrayangle", "12.5"}};
        task["ObsDataParam"] = {
            {"l", "2.5"}, {"beta", "0.8"}, {"lengthObs", "2"}, {"cObs", {"1490.5", "1510.25"}}, {"zObs", {"0", "200"}}
        };
        auto created = AcousticInput::Create(Plan().dump(), task.dump());
        ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
        const auto& input = std::get<AcousticInput>(created);
        const auto& taskParameters = input.TaskParameters();
        if (!taskParameters.observation) {
            FAIL() << "数值字符串观测没有交付";
        }
        EXPECT_EQ(taskParameters.observation->rangeScale, 2500.0);
        auto planned = input.Cases().front().MakePlan(input.Propagation(), input.TaskParameters());
        ASSERT_TRUE(std::holds_alternative<CalculationPlan>(planned));
        const auto& p = std::get<CalculationPlan>(planned).Parameters();
        EXPECT_EQ(p.solver.verticalArray.elementCount, mode == 1 ? 5U : 18U);
        EXPECT_EQ(p.solver.verticalArray.elementSpacing, 2.54);
        EXPECT_EQ(p.solver.verticalArray.actual.phaseSign, -1);
        EXPECT_EQ(p.solver.settings.fieldMode, acoustic::FieldMode::kCoherent);
        EXPECT_EQ(p.solver.verticalArray.actual.steeringAngle, 12.5);
    }
}
TEST(AcousticInputTest, SingleAndNotCalculatedDoNotRequireUnusedObservationOrSolverRunType)
{
    auto task = Task();
    task["acoustics"]["dataOrigionType"] = 7;
    task["AcousticParamsData"]["runType"] = "Ray";
    auto created = AcousticInput::Create(Plan(3, 1).dump(), task.dump());
    ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
    EXPECT_FALSE(std::get<AcousticInput>(created).Cases().front().IsCalculated(1));
    EXPECT_FALSE(std::get<AcousticInput>(created).TaskParameters().observation.has_value());
    EXPECT_TRUE(std::holds_alternative<acoustic::InputFailure>(AcousticInput::Create(Plan(4).dump(), task.dump())));
}
TEST(AcousticInputTest, UsesOnlyExactOriginPredicateAndHasNoArbitraryPhysicalLimits)
{
    auto created = AcousticCase::Create(0, -250.0, 20.5, 2000000.0, 30.0, -1.0, 4);
    ASSERT_TRUE(std::holds_alternative<AcousticCase>(created));
    const auto& item = std::get<AcousticCase>(created);
    EXPECT_TRUE(item.CanPropagate(-1.0, {1500.0, 1000.0}));
    EXPECT_TRUE(item.CanPropagate(0.0, {1500.0, 1000.0}));
    EXPECT_TRUE(item.CanPropagate(1000.0, {1500.0, 1000.0}));
    EXPECT_FALSE(item.CanPropagate(1000.1, {1500.0, 1000.0}));
    EXPECT_FALSE(item.CanPropagate(1.0, {std::numeric_limits<double>::quiet_NaN(), 1000.0}));
    // 不把Bathy NaN另造为无传播；不安全输入在物理/读取边界准确失败。
    EXPECT_TRUE(item.CanPropagate(1.0, {1500.0, std::numeric_limits<double>::quiet_NaN()}));
    auto plan = Plan();
    plan["propagation"]["directions"] = std::vector<double>(70, 90.0);
    plan["propagation"]["calRange"] = 1500.0;
    plan["cases"][0]["frequency"] = 2000000.0;
    EXPECT_TRUE(std::holds_alternative<AcousticInput>(AcousticInput::Create(plan.dump(), Task().dump())));
}
TEST(AcousticInputTest, LocalNoPropagationRetainsUnusedRawRunTypeAndBuildsOnlyPreparationRecipe)
{
    for (const auto* mode : {"Ray", "unknown"}) {
        auto task = Task();
        task["AcousticParamsData"]["runType"] = mode;
        auto created = AcousticInput::Create(Plan(3).dump(), task.dump());
        ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
        const auto& input = std::get<AcousticInput>(created);
        const auto& item = input.Cases().front();
        EXPECT_EQ(input.TaskParameters().runType, mode);
        EXPECT_FALSE(item.CanPropagate(item.TargetDepth(), {1500.0, 0.0}));
        EXPECT_TRUE(std::holds_alternative<CalculationPlan>(item.MakePlan(input.Propagation(), input.TaskParameters()))
        );
        // 原值保留；真实传播边界仍会明确拒绝，不以默认I模式求解。
        EXPECT_TRUE(item.CheckPropagationMode(input.TaskParameters()).has_value());
    }
}
TEST(AcousticInputTest, MixedLocalAndPropagatingRolesRequireAnActualTlMode)
{
    for (const auto* mode : {"Ray", "Arrivals", "EigenRay", "unknown"}) {
        auto task = Task();
        task["AcousticParamsData"]["runType"] = mode;
        auto created = AcousticInput::Create(Plan().dump(), task.dump());
        ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
        const auto& input = std::get<AcousticInput>(created);
        const auto& item = input.Cases().front();
        const auto sources = item.Sources();
        ASSERT_EQ(sources.size(), 2U);
        EXPECT_FALSE(item.CanPropagate(sources[0].sourceDepth, {1500.0, 40.0}));
        EXPECT_TRUE(item.CanPropagate(sources[1].sourceDepth, {1500.0, 40.0}));
        EXPECT_TRUE(item.CheckPropagationMode(input.TaskParameters()).has_value());
    }
}
TEST(AcousticInputTest, ExplicitOriginalArraysOverrideRawRayModeBeforePropagationValidation)
{
    for (const auto mode : {1, 2}) {
        auto task = Task();
        task["AcousticParamsData"]["runType"] = "Ray";
        task["acoustics"]["arraymode"] = mode;
        auto created = AcousticInput::Create(Plan().dump(), task.dump());
        ASSERT_TRUE(std::holds_alternative<AcousticInput>(created));
        const auto& input = std::get<AcousticInput>(created);
        const auto& item = input.Cases().front();
        EXPECT_FALSE(item.CheckPropagationMode(input.TaskParameters()).has_value());
        auto plan = item.MakePlan(input.Propagation(), input.TaskParameters());
        ASSERT_TRUE(std::holds_alternative<CalculationPlan>(plan));
        EXPECT_EQ(
            std::get<CalculationPlan>(plan).Parameters().solver.settings.fieldMode, acoustic::FieldMode::kCoherent
        );
        EXPECT_EQ(std::get<CalculationPlan>(plan).Parameters().solver.verticalArray.elementCount, mode == 1 ? 5U : 18U);
    }
}
}  // namespace
}  // namespace dcp::acoustic_plugin
