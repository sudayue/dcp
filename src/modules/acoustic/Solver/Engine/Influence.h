#ifndef DCP_ACOUSTIC_ENGINE_INFLUENCE_H
#define DCP_ACOUSTIC_ENGINE_INFLUENCE_H

#include "EngineParameters.h"
#include "Interpolation.h"
#include "SoundSpeed.h"

namespace dcp::acoustic::engine {

bool InitInfluence(InfluenceRayInfo& inflray, const Ray2DPoint& point0, RayID& rinit, const Vector2d& gradc,
                   const Position& pos, const AnglesStructure& angles, const BeamStructure& beam, SSPStructure& ssp,
                   double freq, int& iSegr, int& iSegz);

bool StepInfluenceCervenyRayCen(const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray,
                                std::complex<float>* uAllSources, const BdryType* bdry, const Position& pos,
                                const BeamStructure& beam);

bool StepInfluenceCervenyCart(const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, int is,
                              std::complex<float>* uAllSources, const BdryType* bdry, SSPStructure& ssp, int& iSegr,
                              int& iSegz, const Position& pos, const BeamStructure& beam);

bool InfluenceGeoCore(double s, double n1, const Vector2d& dq, const std::complex<double>& dtau, int ir, int iz,
                      const Ray2DPoint& point0, const Ray2DPoint& point1, const InfluenceRayInfo& inflray,
                      std::complex<float>* uAllSources, const Position& pos, const BeamStructure& beam);

bool StepInfluenceGeoRayCen(const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray,
                            std::complex<float>* uAllSources, const Position* pos, const BeamStructure& beam);

bool StepInfluenceGeoCart(const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray,
                          std::complex<float>* uAllSources, const Position* pos, const BeamStructure* beam);

bool StepInfluenceSgb(const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, int32_t is,
                      std::complex<float>* uAllSources, const Position* pos, const BeamStructure* beam);

bool StepInfluence(const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, int32_t is,
                   std::complex<float>* uAllSources, const BdryType* bdry, SSPStructure* ssp, const Position* pos,
                   const BeamStructure* beam, int& iSegr, int& iSegz);

void ApplyContribution(std::complex<float>* uAllSources, double cnst, double w, double omega,
                       std::complex<double> delay, double phaseInt, int ir, int iz, const InfluenceRayInfo& inflray,
                       const Position& pos, const BeamStructure& beam);

void AddToField(std::complex<float>* uAllSources, const std::complex<float>& dfield, int32_t ir, int32_t iz,
                const InfluenceRayInfo& inflray, const Position* pos);

void ScalePressure(double dalpha, double c, VectorXd& r, std::complex<float>* uSingleSource, int nRz, int nr,
                   double freq, const BeamStructure* beam);

bool IsDuplicatePoint(const Ray2DPoint& point0, const Ray2DPoint& point1, bool constThresh);
int RToIR(double r, const Position* pos);
void AdjustSigma(double& sigma, const Ray2DPoint& point0, const Ray2DPoint& point1, const InfluenceRayInfo& inflray,
                 const BeamStructure& beam);
double GaussScaleFactor();
double QScalar(const Vector2d& q);
double QScalar(const MatrixXd& q);
void ComputeNormalRangeIndex(double& n, double& r, int& ir, const Vector2d& x, const Vector2d& normal, double zR,
                             const Position& pos);

std::complex<double> PickEpsilon(double omega, double c, const Vector2d& gradc, double angle, double dangle,
                                 const BeamStructure& beam);

std::complex<double> ComputeGamma(const Ray2DPoint& point, const std::complex<double>& pB,
                                  const std::complex<double>& qB, SSPStructure& ssp, int& iSegr, int& iSegz);

void ComputeEpsilonPQ(std::complex<double>& eps, std::complex<double>& pB, std::complex<double>& qB,
                      const Ray2DPoint& point, const InfluenceRayInfo& inflray, const BeamStructure& beam);

Vector2d FlipBeamForImage(const Vector2d& x, int image, const BdryType* bdry);
Vector2d FlipNormalForImage(const Vector2d& rayn, int32_t image);

double FinalPhase(const Ray2DPoint& point, const InfluenceRayInfo& inflray, double q);
bool IsAtCaustic(const InfluenceRayInfo& inflray, double q, bool qleq0);
void IncPhaseIfCaustic(InfluenceRayInfo& inflray, double q, bool qleq0);
void ReceiverAngles(double& rcvrDeclAngle, double& rcvrAzimAngle, const Vector2d& rayt,
                    const InfluenceRayInfo& inflray);

double Hermite(double x, double x1, double x2);
void BranchCut(std::complex<double> q1C, std::complex<double> q2C, BeamOptions::BeamWidthKind beamWidthKind, int& kmah);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_INFLUENCE_H
