#include <string>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "Protocol/Acoustic/CalculationJson.h"

namespace dcp::acoustic {
namespace {
using Json = nlohmann::json;
Json Request()
{
    return {
        {"longitude_deg", 120.0},
        {"latitude_deg", 20.0},
        {"frequency_hz", 100.0},
        {"bearings_deg", {90.0, 0.0, 90.0}},
        {"sources", {{"mode", "Single"}, {"source_depth_m", 30.0}}},
        {"max_range_m", 1000.0},
        {"range_step_m", 100.0},
        {"depth_step_m", 20.0},
        {"solver", {{"ray_count", 21}}},
        {"environment",
         {{"sound_speed", {{"dataset_id", "sound"}, {"time_index", 2}}},
          {"bathymetry", {{"dataset_id", "bottom"}}},
          {"bottom_range_m", Json::array()},
          {"bottom_materials",
           {{{"compressional_speed_mps", 1600.0},
             {"compressional_attenuation_db_per_wavelength", 0.8},
             {"shear_speed_mps", 0.0},
             {"shear_attenuation_db_per_wavelength", 0.0},
             {"density_g_per_cm3", 1.8}}}}}}
    };
}
TEST(CalculationJsonTest, PreservesDuplicateOrderDatasetIndexAndExclusiveSourceRoles)
{
    const auto parsed = DecodeCalculationRequest(Request().dump());
    ASSERT_TRUE(std::holds_alternative<CalculationRequest>(parsed));
    const auto& request = std::get<CalculationRequest>(parsed);
    EXPECT_EQ(request.calculation.bearingsDeg, (std::vector<double>{90.0, 0.0, 90.0}));
    EXPECT_EQ(request.soundSpeed.timeIndex, 2U);
    EXPECT_EQ(request.bathymetry.timeIndex, 0U);
    EXPECT_EQ(request.bottomMaterials.front().densityGPerCm3, 1.8);
    for (const auto* mode : {"ACT", "MIX"}) {
        auto json = Request();
        json["sources"] = {{"mode", mode}, {"transmit_depth_m", 30.0}, {"receive_depth_m", 40.0}};
        EXPECT_TRUE(std::holds_alternative<CalculationRequest>(DecodeCalculationRequest(json.dump())));
        json["sources"]["source_depth_m"] = 10;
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
        {"min_launch_angle_deg", -70},
        {"max_launch_angle_deg", 70},
        {"step_m", 5},
        {"box_range_m", 3000},
        {"box_depth_m", 1000},
        {"vertical_array",
         {{"enabled", false},
          {"element_count", 0},
          {"element_spacing_m", 2.54},
          {"element_depths_m", Json::array()},
          {"steering_angle_deg", 10},
          {"normalize_power", true},
          {"phase_sign", -1}}}
    };
    json["environment"]["observation"] = {
        {"depth_m", {0, 100}}, {"speed_mps", {1500, 1490}}, {"range_scale_m", 1000}, {"beta", 0.5}
    };
    const auto parsed = DecodeCalculationRequest(json.dump());
    ASSERT_TRUE(std::holds_alternative<CalculationRequest>(parsed));
    const auto& request = std::get<CalculationRequest>(parsed);
    EXPECT_EQ(request.calculation.solver.soundSpeedInterpolation, SoundSpeedInterpolation::kPchip);
    EXPECT_EQ(request.calculation.solver.absorptionModel, AbsorptionModel::kThorp);
    EXPECT_EQ(request.calculation.solver.boxRangeM, 3000);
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
    json["frequency_hz"] = true;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["solver"]["sound_speed_interpolation"] = "Unknown";
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    json = Request();
    json["bearings_deg"] = std::vector<double>(512, 0.0);
    json["sources"] = {{"mode", "ACT"}, {"transmit_depth_m", 20}, {"receive_depth_m", 30}};
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest(json.dump())));
    EXPECT_TRUE(std::holds_alternative<InputFailure>(DecodeCalculationRequest("{invalid")));
}
}  // namespace
}  // namespace dcp::acoustic
