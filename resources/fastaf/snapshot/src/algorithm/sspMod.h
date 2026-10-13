#ifndef SSPMOD_H
#define SSPMOD_H
#include "bhc_params.h"
#include "splinec.h"
#include "pchipMod.h"
#include <iostream>

void EvaluateSSP(const Vector2d &x, double freq, int &iSegz, int &iSegr,SSPStructure &SSP,SSPOutput &SSPOut);

void n2Linear(const Vector2d &x, double freq, int &iSegz,SSPStructure &SSP, SSPOutput &SSPOut);
void cLinear(const Vector2d &x, double freq, int &iSegz, SSPStructure &SSP, SSPOutput &SSPOut);
void cPCHIP(const Vector2d &x, double freq, int &iSegz, SSPStructure &SSP, SSPOutput &SSPOut);
void cCubic(const Vector2d &x, double freq, int &iSegz, SSPStructure &SSP, SSPOutput &SSPOut);
void Quad(const Vector2d &x, double freq, int &iSegz, int &iSegr, SSPStructure &SSP, SSPOutput &SSPOut);

void Analytic(const Vector2d &x, SSPOutput &SSPOut);
void AnalyticCosh(const Vector2d &x, SSPOutput &SSPOut);





#endif // SSPMOD_H