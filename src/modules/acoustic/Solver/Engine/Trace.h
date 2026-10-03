#ifndef DCP_ACOUSTIC_ENGINE_TRACE_H
#define DCP_ACOUSTIC_ENGINE_TRACE_H

#include "Boundary.h"
#include "EngineParameters.h"
#include "Influence.h"
#include "SoundSpeed.h"
#include "Step.h"

namespace dcp::acoustic::engine {

void Reflect2D(const EngineParameters& params, Ray2DPoint& oldPoint, Ray2DPoint& newPoint, bool isTop, Vector2d tBdry,
               Vector2d nBdry, double kappa, int& iSegz, int& iSegr, std::complex<double> halfSpaceCp,
               std::complex<double> halfSpaceCs, double halfSpaceDensity);

void InterpolateReflectionCoefficient(ReflectionCoefficient& rInt, Matrix<ReflectionCoefficient, 1, Dynamic>& r);

void Distances2D(Vector2d rayx, Vector2d topx, Vector2d botx, Vector2d topn, Vector2d botn, Vector2d& dTop,
                 Vector2d& dBot, double& distTop, double& distBot);

bool RayInit(RayID& rInit, Vector2d& xs, Ray2DPoint& point0, Vector2d& gradc, double& rho, int& isegTop, int& isegBot,
             Vector2d& rTopSeg, Vector2d& rBotSeg, Vector2d& dEndTop, Vector2d& dEndBot, double& distBegTop,
             double& distBegBot, const EngineParameters& params, BoundaryState& boundaryState);

bool RayUpdate(Ray2DPoint& oldPoint, Ray2DPoint& newPoint, Ray2DPoint& newNewPoint, int& isegTop, int& isegBot,
               Vector2d& rTopSeg, Vector2d& rBotSeg, Vector2d& dEndTop, Vector2d& dEndBot, double& distBegTop,
               double& distBegBot, double& distEndTop, double& distEndBot, int& iSegz, int& iSegr, bool& isTopRefl,
               bool& isBotRefl, const EngineParameters& params, BoundaryState& boundaryState);

bool RayTerminate(Ray2DPoint& point, int& nsteps, int is, double& distBegTop, double& distEndTop, double& distBegBot,
                  double& distEndBot, const EngineParameters& params);

bool MainFieldMode(RayID& rinit, std::complex<float>* uAllSource, const EngineParameters& params);

int FindRoot(VectorXd& sbpTheta, double srcDeclAngle);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_TRACE_H
