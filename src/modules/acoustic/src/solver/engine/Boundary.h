#ifndef DCP_ACOUSTIC_ENGINE_BOUNDARY_H
#define DCP_ACOUSTIC_ENGINE_BOUNDARY_H

#include "EngineParameters.h"

namespace dcp::acoustic::engine {

void ComputeBdryTangentNormal(EngineParameters& params);
void GetTopSeg(const EngineParameters& params, double r, int& i, Vector2d& rTopSeg);
void GetBotSeg(const EngineParameters& params, double r, int& i, Vector2d& rBotSeg);

bool IsLong(const BoundaryShapeMode& bdryType);
bool IsShort(const BoundaryShapeMode& bdryType);
bool IsCurve(const BoundaryShapeMode& bdryType);
bool IsLinear(const BoundaryShapeMode& bdryType);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_BOUNDARY_H
