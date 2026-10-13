#ifndef DCP_ACOUSTIC_PROTOCOL_CODEC_ENUMS_H
#define DCP_ACOUSTIC_PROTOCOL_CODEC_ENUMS_H

#include <cstdint>
#include <stdexcept>

#include "acoustic/AcousticResultTypes.h"
#include "acoustic_v2.pb.h"

namespace dcp::acoustic::codec_detail {

inline std::uint64_t EncodeEnum(SourceRole value)
{
    switch (value) {
        case SourceRole::kSingle:
            return v2::SOURCE_ROLE_SINGLE;
        case SourceRole::kTransmit:
            return v2::SOURCE_ROLE_TRANSMIT;
        case SourceRole::kReceive:
            return v2::SOURCE_ROLE_RECEIVE;
    }
    throw std::invalid_argument("声学 v2 SourceRole 业务枚举无效");
}

inline SourceRole DecodeSourceRole(std::uint64_t value)
{
    switch (value) {
        case v2::SOURCE_ROLE_SINGLE:
            return SourceRole::kSingle;
        case v2::SOURCE_ROLE_TRANSMIT:
            return SourceRole::kTransmit;
        case v2::SOURCE_ROLE_RECEIVE:
            return SourceRole::kReceive;
    }
    throw std::invalid_argument("声学 v2 SourceRole 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(FieldMode value)
{
    switch (value) {
        case FieldMode::kIncoherent:
            return v2::FIELD_MODE_INCOHERENT;
        case FieldMode::kCoherent:
            return v2::FIELD_MODE_COHERENT;
        case FieldMode::kSemiCoherent:
            return v2::FIELD_MODE_SEMI_COHERENT;
    }
    throw std::invalid_argument("声学 v2 FieldMode 业务枚举无效");
}

inline FieldMode DecodeFieldMode(std::uint64_t value)
{
    switch (value) {
        case v2::FIELD_MODE_INCOHERENT:
            return FieldMode::kIncoherent;
        case v2::FIELD_MODE_COHERENT:
            return FieldMode::kCoherent;
        case v2::FIELD_MODE_SEMI_COHERENT:
            return FieldMode::kSemiCoherent;
    }
    throw std::invalid_argument("声学 v2 FieldMode 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(BeamType value)
{
    switch (value) {
        case BeamType::kGeometricCartesian:
            return v2::BEAM_TYPE_GEOMETRIC_CARTESIAN;
        case BeamType::kGeometricRayCentered:
            return v2::BEAM_TYPE_GEOMETRIC_RAY_CENTERED;
        case BeamType::kGaussianCartesian:
            return v2::BEAM_TYPE_GAUSSIAN_CARTESIAN;
        case BeamType::kGaussianRayCentered:
            return v2::BEAM_TYPE_GAUSSIAN_RAY_CENTERED;
        case BeamType::kGaussianSimple:
            return v2::BEAM_TYPE_GAUSSIAN_SIMPLE;
        case BeamType::kCervenyCartesian:
            return v2::BEAM_TYPE_CERVENY_CARTESIAN;
        case BeamType::kCervenyRayCentered:
            return v2::BEAM_TYPE_CERVENY_RAY_CENTERED;
    }
    throw std::invalid_argument("声学 v2 BeamType 业务枚举无效");
}

inline BeamType DecodeBeamType(std::uint64_t value)
{
    switch (value) {
        case v2::BEAM_TYPE_GEOMETRIC_CARTESIAN:
            return BeamType::kGeometricCartesian;
        case v2::BEAM_TYPE_GEOMETRIC_RAY_CENTERED:
            return BeamType::kGeometricRayCentered;
        case v2::BEAM_TYPE_GAUSSIAN_CARTESIAN:
            return BeamType::kGaussianCartesian;
        case v2::BEAM_TYPE_GAUSSIAN_RAY_CENTERED:
            return BeamType::kGaussianRayCentered;
        case v2::BEAM_TYPE_GAUSSIAN_SIMPLE:
            return BeamType::kGaussianSimple;
        case v2::BEAM_TYPE_CERVENY_CARTESIAN:
            return BeamType::kCervenyCartesian;
        case v2::BEAM_TYPE_CERVENY_RAY_CENTERED:
            return BeamType::kCervenyRayCentered;
    }
    throw std::invalid_argument("声学 v2 BeamType 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(BeamWidth value)
{
    switch (value) {
        case BeamWidth::kMinimum:
            return v2::BEAM_WIDTH_MINIMUM;
        case BeamWidth::kSpaceFilling:
            return v2::BEAM_WIDTH_SPACE_FILLING;
        case BeamWidth::kWkb:
            return v2::BEAM_WIDTH_WKB;
        case BeamWidth::kCerveny:
            return v2::BEAM_WIDTH_CERVENY;
        case BeamWidth::kNone:
            return v2::BEAM_WIDTH_NONE;
    }
    throw std::invalid_argument("声学 v2 BeamWidth 业务枚举无效");
}

inline BeamWidth DecodeBeamWidth(std::uint64_t value)
{
    switch (value) {
        case v2::BEAM_WIDTH_MINIMUM:
            return BeamWidth::kMinimum;
        case v2::BEAM_WIDTH_SPACE_FILLING:
            return BeamWidth::kSpaceFilling;
        case v2::BEAM_WIDTH_WKB:
            return BeamWidth::kWkb;
        case v2::BEAM_WIDTH_CERVENY:
            return BeamWidth::kCerveny;
        case v2::BEAM_WIDTH_NONE:
            return BeamWidth::kNone;
    }
    throw std::invalid_argument("声学 v2 BeamWidth 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(BeamCurvature value)
{
    switch (value) {
        case BeamCurvature::kSingle:
            return v2::BEAM_CURVATURE_SINGLE;
        case BeamCurvature::kDouble:
            return v2::BEAM_CURVATURE_DOUBLE;
        case BeamCurvature::kZero:
            return v2::BEAM_CURVATURE_ZERO;
    }
    throw std::invalid_argument("声学 v2 BeamCurvature 业务枚举无效");
}

inline BeamCurvature DecodeBeamCurvature(std::uint64_t value)
{
    switch (value) {
        case v2::BEAM_CURVATURE_SINGLE:
            return BeamCurvature::kSingle;
        case v2::BEAM_CURVATURE_DOUBLE:
            return BeamCurvature::kDouble;
        case v2::BEAM_CURVATURE_ZERO:
            return BeamCurvature::kZero;
    }
    throw std::invalid_argument("声学 v2 BeamCurvature 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(SoundSpeedInterpolation value)
{
    switch (value) {
        case SoundSpeedInterpolation::kLinear:
            return v2::SOUND_SPEED_INTERPOLATION_LINEAR;
        case SoundSpeedInterpolation::kN2Linear:
            return v2::SOUND_SPEED_INTERPOLATION_N2_LINEAR;
        case SoundSpeedInterpolation::kPchip:
            return v2::SOUND_SPEED_INTERPOLATION_PCHIP;
        case SoundSpeedInterpolation::kCubic:
            return v2::SOUND_SPEED_INTERPOLATION_CUBIC;
        case SoundSpeedInterpolation::kQuadratic:
            return v2::SOUND_SPEED_INTERPOLATION_QUADRATIC;
    }
    throw std::invalid_argument("声学 v2 SoundSpeedInterpolation 业务枚举无效");
}

inline SoundSpeedInterpolation DecodeSoundSpeedInterpolation(std::uint64_t value)
{
    switch (value) {
        case v2::SOUND_SPEED_INTERPOLATION_LINEAR:
            return SoundSpeedInterpolation::kLinear;
        case v2::SOUND_SPEED_INTERPOLATION_N2_LINEAR:
            return SoundSpeedInterpolation::kN2Linear;
        case v2::SOUND_SPEED_INTERPOLATION_PCHIP:
            return SoundSpeedInterpolation::kPchip;
        case v2::SOUND_SPEED_INTERPOLATION_CUBIC:
            return SoundSpeedInterpolation::kCubic;
        case v2::SOUND_SPEED_INTERPOLATION_QUADRATIC:
            return SoundSpeedInterpolation::kQuadratic;
    }
    throw std::invalid_argument("声学 v2 SoundSpeedInterpolation 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(SurfaceBoundary value)
{
    switch (value) {
        case SurfaceBoundary::kVacuum:
            return v2::SURFACE_TYPE_VACUUM;
        case SurfaceBoundary::kRigid:
            return v2::SURFACE_TYPE_RIGID;
    }
    throw std::invalid_argument("声学 v2 SurfaceBoundary 业务枚举无效");
}

inline SurfaceBoundary DecodeSurfaceBoundary(std::uint64_t value)
{
    switch (value) {
        case v2::SURFACE_TYPE_VACUUM:
            return SurfaceBoundary::kVacuum;
        case v2::SURFACE_TYPE_RIGID:
            return SurfaceBoundary::kRigid;
    }
    throw std::invalid_argument("声学 v2 SurfaceBoundary 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(BottomBoundary value)
{
    switch (value) {
        case BottomBoundary::kHalfSpace:
            return v2::BOTTOM_TYPE_HALF_SPACE;
        case BottomBoundary::kVacuum:
            return v2::BOTTOM_TYPE_VACUUM;
        case BottomBoundary::kRigid:
            return v2::BOTTOM_TYPE_RIGID;
    }
    throw std::invalid_argument("声学 v2 BottomBoundary 业务枚举无效");
}

inline BottomBoundary DecodeBottomBoundary(std::uint64_t value)
{
    switch (value) {
        case v2::BOTTOM_TYPE_HALF_SPACE:
            return BottomBoundary::kHalfSpace;
        case v2::BOTTOM_TYPE_VACUUM:
            return BottomBoundary::kVacuum;
        case v2::BOTTOM_TYPE_RIGID:
            return BottomBoundary::kRigid;
    }
    throw std::invalid_argument("声学 v2 BottomBoundary 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(AttenuationUnit value)
{
    switch (value) {
        case AttenuationUnit::kDbPerWavelength:
            return v2::ATTENUATION_UNIT_DB_PER_WAVELENGTH;
        case AttenuationUnit::kDbPerMeterKilohertz:
            return v2::ATTENUATION_UNIT_DB_PER_LENGTH_FREQUENCY;
        case AttenuationUnit::kParameterLoss:
            return v2::ATTENUATION_UNIT_PARAMETERS_LOSS;
        case AttenuationUnit::kDbPerMeter:
            return v2::ATTENUATION_UNIT_DB_PER_LENGTH;
        case AttenuationUnit::kNepersPerMeter:
            return v2::ATTENUATION_UNIT_NEPERS_PER_LENGTH;
        case AttenuationUnit::kQualityFactor:
            return v2::ATTENUATION_UNIT_QUALITY_FACTOR;
    }
    throw std::invalid_argument("声学 v2 AttenuationUnit 业务枚举无效");
}

inline AttenuationUnit DecodeAttenuationUnit(std::uint64_t value)
{
    switch (value) {
        case v2::ATTENUATION_UNIT_DB_PER_WAVELENGTH:
            return AttenuationUnit::kDbPerWavelength;
        case v2::ATTENUATION_UNIT_DB_PER_LENGTH_FREQUENCY:
            return AttenuationUnit::kDbPerMeterKilohertz;
        case v2::ATTENUATION_UNIT_PARAMETERS_LOSS:
            return AttenuationUnit::kParameterLoss;
        case v2::ATTENUATION_UNIT_DB_PER_LENGTH:
            return AttenuationUnit::kDbPerMeter;
        case v2::ATTENUATION_UNIT_NEPERS_PER_LENGTH:
            return AttenuationUnit::kNepersPerMeter;
        case v2::ATTENUATION_UNIT_QUALITY_FACTOR:
            return AttenuationUnit::kQualityFactor;
    }
    throw std::invalid_argument("声学 v2 AttenuationUnit 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(AbsorptionModel value)
{
    switch (value) {
        case AbsorptionModel::kNone:
            return v2::ABSORPTION_MODEL_NONE;
        case AbsorptionModel::kThorp:
            return v2::ABSORPTION_MODEL_THORP;
        case AbsorptionModel::kFrancoisGarrison:
            return v2::ABSORPTION_MODEL_FRANCOIS_GARRISON;
    }
    throw std::invalid_argument("声学 v2 AbsorptionModel 业务枚举无效");
}

inline AbsorptionModel DecodeAbsorptionModel(std::uint64_t value)
{
    switch (value) {
        case v2::ABSORPTION_MODEL_NONE:
            return AbsorptionModel::kNone;
        case v2::ABSORPTION_MODEL_THORP:
            return AbsorptionModel::kThorp;
        case v2::ABSORPTION_MODEL_FRANCOIS_GARRISON:
            return AbsorptionModel::kFrancoisGarrison;
    }
    throw std::invalid_argument("声学 v2 AbsorptionModel 线上枚举未指定或未知");
}

inline std::uint64_t EncodeEnum(CaseOutcome value)
{
    switch (value) {
        case CaseOutcome::kCalculated:
            return v2::CASE_OUTCOME_CALCULATED;
        case CaseOutcome::kNotCalculated:
            return v2::CASE_OUTCOME_NOT_CALCULATED;
    }
    throw std::invalid_argument("声学 v2 CaseOutcome 业务枚举无效");
}

inline CaseOutcome DecodeCaseOutcome(std::uint64_t value)
{
    switch (value) {
        case v2::CASE_OUTCOME_CALCULATED:
            return CaseOutcome::kCalculated;
        case v2::CASE_OUTCOME_NOT_CALCULATED:
            return CaseOutcome::kNotCalculated;
    }
    throw std::invalid_argument("声学 v2 CaseOutcome 线上枚举未指定或未知");
}

}  // namespace dcp::acoustic::codec_detail

#endif  // DCP_ACOUSTIC_PROTOCOL_CODEC_ENUMS_H
