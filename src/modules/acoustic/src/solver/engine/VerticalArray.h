#ifndef DCP_ACOUSTIC_ENGINE_VERTICAL_ARRAY_H
#define DCP_ACOUSTIC_ENGINE_VERTICAL_ARRAY_H

#include "EngineParameters.h"

namespace dcp::acoustic::engine {

std::vector<double> BuildTxArrayDepths(const TxVerticalArrayConfig& cfg);

std::vector<TxArrayElement> BuildTxArrayWeights(const TxVerticalArrayConfig& cfg, double freqHz, double soundSpeed);
double GetTxArrayReferenceSoundSpeed(const EngineParameters& params);

void CombineTxVerticalArrayPressure(const EngineParameters& params, EngineOutput& output);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_VERTICAL_ARRAY_H
