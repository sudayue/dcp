#ifndef DCP_ACOUSTIC_SECTION_TEST_SUPPORT_H
#define DCP_ACOUSTIC_SECTION_TEST_SUPPORT_H

#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "acoustic/SectionTask.h"

namespace dcp::acoustic::test_support {
inline SectionTask TaskFromReference(const nlohmann::json& input)
{
    SectionTask task;
    task.calculationId = "baseline-calculation";
    task.taskId = "baseline-section";
    task.frequencyHz = input.at("freq").get<double>();
    task.sourceDepthM = input.at("SrcDepth").at(0).get<double>();
    task.grid = {input.at("RecvRange").at("Start"), input.at("RecvRange").at("End"), input.at("RecvRange").at("NRr"),
                 input.at("RecvDepth").at("Start"), input.at("RecvDepth").at("End"), input.at("RecvDepth").at("NRz")};
    const std::map<std::string, FieldMode> modes{{"Coherent", FieldMode::kCoherent},
                                                 {"Incoherent", FieldMode::kIncoherent},
                                                 {"SemiCoherent", FieldMode::kSemiCoherent}};
    task.solver.fieldMode = modes.at(input.at("RunType").get<std::string>());
    const std::map<std::string, BeamType> beams{
        {"G", BeamType::kGeometricCartesian}, {"g", BeamType::kGeometricRayCentered},
        {"B", BeamType::kGaussianCartesian},  {"b", BeamType::kGaussianRayCentered},
        {"SGB", BeamType::kGaussianSimple},   {"C", BeamType::kCervenyCartesian},
        {"R", BeamType::kCervenyRayCentered}};
    task.solver.beamType = beams.at(input.at("BeamType").get<std::string>());
    const auto& ssp = input.at("SSP");
    const std::map<std::string, SoundSpeedInterpolation> interpolation{{"cLinear", SoundSpeedInterpolation::kLinear},
                                                                       {"n2Linear", SoundSpeedInterpolation::kN2Linear},
                                                                       {"cPCHIP", SoundSpeedInterpolation::kPchip},
                                                                       {"cCubic", SoundSpeedInterpolation::kCubic},
                                                                       {"Quad", SoundSpeedInterpolation::kQuadratic}};
    task.solver.soundSpeedInterpolation = interpolation.at(ssp.at("interpType"));
    if (ssp.value("Thorp", false)) {
        task.solver.absorptionModel = AbsorptionModel::kThorp;
    } else if (ssp.value("Franc_Garr", false)) {
        task.solver.absorptionModel = AbsorptionModel::kFrancoisGarrison;
    }
    if (input.at("Boudnary").at("Surface").at("type") == "rigid") {
        task.solver.surfaceBoundary = SurfaceBoundary::kRigid;
    }
    const auto& bottomType = input.at("Boudnary").at("Bottom").at("type");
    if (bottomType == "rigid") {
        task.solver.bottomBoundary = BottomBoundary::kRigid;
    } else if (bottomType == "vacuum") {
        task.solver.bottomBoundary = BottomBoundary::kVacuum;
    }
    task.solver.stepM = input.at("deltas").get<double>();
    task.solver.boxRangeM = input.at("Box").at("r").get<double>() * 1000.0;
    task.solver.boxDepthM = input.at("Box").at("z").get<double>();
    task.solver.rayCount = input.at("Angles").at("NumRays");
    task.solver.minLaunchAngleDeg = input.at("Angles").at("Start");
    task.solver.maxLaunchAngleDeg = input.at("Angles").at("End");
    const auto& sound = input.at("SSP").at("Dim1");
    task.environment.soundSpeed.depthM = sound.at("Depth").get<std::vector<double>>();
    task.environment.soundSpeed.speedMps = sound.at("C").get<std::vector<double>>();
    const auto& bottom = input.at("Boudnary").at("Bottom").at("halfspace");
    task.environment.bathymetry = {{}, {bottom.at("Depth")}};
    task.environment.bottomMaterials = {
        {bottom.at("AlphaR"), bottom.at("AlphaI"), bottom.at("BetaR"), bottom.at("BetaI"), bottom.at("Density")}};
    const auto& vertical = input.at("TxVerticalArray");
    task.solver.verticalArray.enabled = vertical.at("Enable");
    if (task.solver.verticalArray.enabled) {
        auto& array = task.solver.verticalArray;
        array.elementCount = vertical.at("ElementCount");
        array.elementSpacingM = vertical.at("ElementSpacing");
        array.steeringAngleDeg = vertical.at("SteerAngleDeg");
        array.normalizePower = vertical.at("NormalizePower");
        array.phaseSign = vertical.at("PhaseSign");
    }
    return task;
}
}  // namespace dcp::acoustic::test_support

#endif  // DCP_ACOUSTIC_SECTION_TEST_SUPPORT_H
