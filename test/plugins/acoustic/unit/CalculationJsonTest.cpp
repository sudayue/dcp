#include <string>
#include <variant>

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
        {"longitude", 120.0},
        {"latitude", 20.0},
        {"frequency", 100.0},
        {"bearings", {90.0, 0.0, 90.0}},
        {"sources", {{"mode", "Single"}, {"source_depth", 30.0}}},
        {"max_range", 1000.0},
        {"range_step", 100.0},
        {"depth_step", 20.0},
        {"solver", {{"ray_count", 21}}},
        {"environment",
         {{"sound_speed", {{"dataset_id", "sound"}, {"time_index", 2}}},
          {"bathymetry", {{"dataset_id", "bottom"}}},
          {"bottom_range", Json::array()},
          {"bottom_materials",
           {{{"compressional_speed", 1600.0},
             {"compressional_attenuation", 0.8},
             {"shear_speed", 0.0},
             {"shear_attenuation", 0.0},
             {"density", 1.8}}}}}}
    };
}
TEST(CalculationJsonTest, PreservesDuplicateOrderDatasetIndexAndExclusiveSourceRoles)
{
    const auto parsed = DecodeCalculationRequest(Request().dump());
    ASSERT_TRUE(std::holds_alternative<CalculationRequest>(parsed));
    const auto& request = std::get<CalculationRequest>(parsed);
    EXPECT_EQ(request.calculation.bearings, (std::vector<double>{90.0, 0.0, 90.0}));
    EXPECT_EQ(request.soundSpeed.timeIndex, 2U);
    EXPECT_EQ(request.bathymetry.timeIndex, 0U);
    EXPECT_EQ(request.bottomMaterials.front().density, 1.8);
    for (const auto* mode : {"ACT", "MIX"}) {
        auto json = Request();
        json["sources"] = {{"mode", mode}, {"transmit_depth", 30.0}, {"receive_depth", 40.0}};
        EXPECT_TRUE(std::holds_alternative<CalculationRequest>(DecodeCalculationRequest(json.dump())));
        json["sources"]["source_depth"] = 10;
        EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    }
}

TEST(CalculationJsonTest, AcceptsExactSixteenMiBRequestAndRejectsOneExtraByte)
{
    auto bytes = Request().dump();
    bytes.resize(16 * 1024 * 1024, ' ');
    EXPECT_TRUE(std::holds_alternative<CalculationRequest>(DecodeCalculationRequest(bytes)));
    bytes.push_back(' ');
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(bytes)));
}
TEST(CalculationJsonTest, ReadsAllSolverOptionsAndObservationWithoutChangingSupportMatrix)
{
    auto json = Request();
    json["solver"] = {
        {"field_mode", "Coherent"},
        {"beam_type", "GeometricCartesian"},
        {"beam_width", "Minimum"},
        {"beam_curvature", "Single"},
        {"beam_shift", false},
        {"sound_speed_interpolation", "Pchip"},
        {"surface_boundary", "Vacuum"},
        {"bottom_boundary", "HalfSpace"},
        {"absorption_model", "Thorp"},
        {"ray_count", 21},
        {"min_launch_angle", -70},
        {"max_launch_angle", 70},
        {"step", 5},
        {"box_range", 3000},
        {"box_depth", 1000},
        {"vertical_array",
         {{"enabled", false},
          {"element_count", 0},
          {"element_spacing", 2.54},
          {"element_depths", Json::array()},
          {"steering_angle", 10},
          {"normalize_power", true},
          {"phase_sign", -1}}}
    };
    json["environment"]["observation"] = {
        {"depth", {0, 100}}, {"speed", {1500, 1490}}, {"range_scale", 1000}, {"beta", 0.5}
    };
    const auto parsed = DecodeCalculationRequest(json.dump());
    ASSERT_TRUE(std::holds_alternative<CalculationRequest>(parsed));
    const auto& request = std::get<CalculationRequest>(parsed);
    EXPECT_EQ(request.calculation.solver.soundSpeedInterpolation, SoundSpeedInterpolation::kPchip);
    EXPECT_EQ(request.calculation.solver.absorptionModel, AbsorptionModel::kThorp);
    EXPECT_EQ(request.calculation.solver.boxRange, 3000);
    ASSERT_TRUE(request.observation);
    if (request.observation) {
        EXPECT_EQ(request.observation->beta, 0.5);
    }
}
TEST(CalculationJsonTest, RejectsPathsWrongTypesUnknownEnumsAndTaskCountBeforeDispatch)
{
    auto json = Request();
    json["environment"]["sound_speed"]["path"] = "/tmp/data.nc";
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["environment"]["sound_speed"]["time_index"] = -1;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["frequency"] = true;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["solver"]["sound_speed_interpolation"] = "Unknown";
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["bearings"] = std::vector<double>(512, 0.0);
    json["sources"] = {{"mode", "ACT"}, {"transmit_depth", 20}, {"receive_depth", 30}};
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest("{invalid")));
}
}  // namespace
}  // namespace dcp::acoustic_plugin
