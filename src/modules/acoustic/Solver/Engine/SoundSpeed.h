#ifndef DCP_ACOUSTIC_ENGINE_SOUND_SPEED_H
#define DCP_ACOUSTIC_ENGINE_SOUND_SPEED_H

#include <iostream>

#include "EngineParameters.h"
#include "Pchip.h"
#include "Spline.h"

namespace dcp::acoustic::engine {

void EvaluateSSP(const Vector2d& x, int& iSegz, int& iSegr, SSPStructure& ssp, SSPOutput& sspOut);

void N2Linear(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut);
void CLinear(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut);
void CPchip(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut);
void CCubic(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut);
void Quad(const Vector2d& x, int& iSegz, int& iSegr, SSPStructure& ssp, SSPOutput& sspOut);

/** @brief 复现原声速剖面预处理，调用者已验证轴和数值。 */
void PrepareSoundSpeed(EngineParameters& params);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_SOUND_SPEED_H
