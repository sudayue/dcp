#ifndef STEP_H
#define STEP_H

#include <cmath>
#include "bhc_params.h"
#include "sspMod.h"

// void Step2D(double* ray0, double* ray2,
//     Vector2d Topx, Vector2d Topn, Vector2d Botx, Vector2d Botn, parameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSegz, int& iSegr);
void Step2D(Ray2DPoint& ray0, Ray2DPoint& ray2,
    Vector2d Topx, Vector2d Topn, Vector2d Botx, Vector2d Botn, const parameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSegz, int& iSegr);
void ReduceStep2D(Vector2d x0, Vector2d urayt, int iSegz0, int iSegr0, Vector2d Topx, Vector2d Topn, Vector2d Botx, Vector2d Botn, double& h,
    const parameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSmallStepCtr);










#endif // STEP_H