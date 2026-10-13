#ifndef DCP_TEST_SUPPORT_ACOUSTIC_SECTION_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_ACOUSTIC_SECTION_TEST_SUPPORT_H

#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "acoustic/AcousticTypes.h"

namespace dcp::acoustic::test_support {
inline SectionInput InputFromReference(const nlohmann::json& input)
{
    SectionInput task;
    task.frequency = input.at("freq").get<double>();
    task.sourceDepth = input.at("SrcDepth").at(0).get<double>();
    task.grid = {input.at("RecvRange").at("Start"), input.at("RecvRange").at("End"), input.at("RecvRange").at("NRr"),
                 input.at("RecvDepth").at("Start"), input.at("RecvDepth").at("End"), input.at("RecvDepth").at("NRz")};
    const std::map<std::string, FieldMode> modes{
        {"Coherent", FieldMode::kCoherent},
        {"Incoherent", FieldMode::kIncoherent},
        {"SemiCoherent", FieldMode::kSemiCoherent}
    };
    task.solver.settings.fieldMode = modes.at(input.at("RunType").get<std::string>());
    const std::map<std::string, BeamType> beams{
        {"G", BeamType::kGeometricCartesian}, {"g", BeamType::kGeometricRayCentered},
        {"B", BeamType::kGaussianCartesian},  {"b", BeamType::kGaussianRayCentered},
        {"SGB", BeamType::kGaussianSimple},   {"C", BeamType::kCervenyCartesian},
        {"R", BeamType::kCervenyRayCentered}
    };
    task.solver.settings.beamType = beams.at(input.at("BeamType").get<std::string>());
    const auto& ssp = input.at("SSP");
    const std::map<std::string, SoundSpeedInterpolation> interpolation{
        {"cLinear", SoundSpeedInterpolation::kLinear},
        {"n2Linear", SoundSpeedInterpolation::kN2Linear},
        {"cPCHIP", SoundSpeedInterpolation::kPchip},
        {"cCubic", SoundSpeedInterpolation::kCubic},
        {"Quad", SoundSpeedInterpolation::kQuadratic}
    };
    task.solver.settings.soundSpeedInterpolation = interpolation.at(ssp.at("interpType"));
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
    task.solver.settings.step = input.at("deltas").get<double>();
    task.solver.settings.boxRange = input.at("Box").at("r").get<double>() * 1000.0;
    task.solver.settings.boxDepth = input.at("Box").at("z").get<double>();
    task.solver.settings.rayCount = input.at("Angles").at("NumRays");
    task.solver.settings.minLaunchAngle = input.at("Angles").at("Start");
    task.solver.settings.maxLaunchAngle = input.at("Angles").at("End");
    const auto& sound = input.at("SSP").at("Dim1");
    task.medium.soundSpeed.depth = sound.at("Depth").get<std::vector<double>>();
    task.medium.soundSpeed.speed = sound.at("C").get<std::vector<double>>();
    const auto& bottom = input.at("Boudnary").at("Bottom").at("halfspace");
    task.medium.bathymetry = {{}, {bottom.at("Depth")}};
    task.medium.bottomMaterials = {
        {bottom.at("AlphaR"), bottom.at("AlphaI"), bottom.at("BetaR"), bottom.at("BetaI"), bottom.at("Density")}
    };
    const auto& vertical = input.at("TxVerticalArray");
    task.solver.verticalArray.enabled = vertical.at("Enable");
    if (task.solver.verticalArray.enabled) {
        auto& array = task.solver.verticalArray;
        array.elementCount = vertical.at("ElementCount");
        array.elementSpacing = vertical.at("ElementSpacing");
        array.actual.steeringAngle = vertical.at("SteerAngleDeg");
        array.actual.normalizePower = vertical.at("NormalizePower");
        array.actual.phaseSign = vertical.at("PhaseSign");
    }
    return task;
}
}  // namespace dcp::acoustic::test_support

#endif  // DCP_TEST_SUPPORT_ACOUSTIC_SECTION_TEST_SUPPORT_H
