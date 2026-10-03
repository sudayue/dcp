#ifndef DCP_ACOUSTIC_ENGINE_STEP_H
#define DCP_ACOUSTIC_ENGINE_STEP_H

#include <cmath>

#include "EngineParameters.h"
#include "SoundSpeed.h"

namespace dcp::acoustic::engine {

void Step2D(Ray2DPoint& ray0, Ray2DPoint& ray2, Vector2d topx, Vector2d topn, Vector2d botx, Vector2d botn,
            const EngineParameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSegz, int& iSegr);
void ReduceStep2D(Vector2d x0, Vector2d urayt, int iSegz0, int iSegr0, Vector2d topx, Vector2d topn, Vector2d botx,
                  Vector2d botn, double& h, const EngineParameters& params, Vector2d rTopSeg, Vector2d rBotSeg,
                  int& iSmallStepCtr);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_STEP_H
