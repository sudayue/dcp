#ifndef DCP_ACOUSTIC_ENGINE_ATTENUATION_H
#define DCP_ACOUSTIC_ENGINE_ATTENUATION_H

#include <cmath>

#include "EngineParameters.h"

namespace dcp::acoustic::engine {

std::complex<double> ComplexSoundSpeed(double c, double alpha, double freq, const AttenuationMode& attenUnit);
double FrancGarr(double f);

bool IsThorpe(const AttenuationMode& attenUnit);
bool IsFrancGarr(const AttenuationMode& attenUnit);

bool IsFrequencyLoss(const AttenuationMode& attenUnit);
bool IsParameterLoss(const AttenuationMode& attenUnit);
bool IsMeterLoss(const AttenuationMode& attenUnit);
bool IsNeperLoss(const AttenuationMode& attenUnit);
bool IsQualityLoss(const AttenuationMode& attenUnit);
bool IsWavelengthLoss(const AttenuationMode& attenUnit);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_ATTENUATION_H
