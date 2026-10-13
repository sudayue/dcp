#ifndef DCP_ACOUSTIC_ENGINE_INTERPOLATION_H
#define DCP_ACOUSTIC_ENGINE_INTERPOLATION_H

#include "EngineParameters.h"

namespace dcp::acoustic::engine {

void Linspace(double a, double b, int n, Eigen::VectorXd& x);
void SubTab(VectorXd& x, int nx);
void Sort(VectorXd& x, int n);

int GetNumJobs(const Position* pos, const AnglesStructure* angles);
bool GetJobIndex(RayID& rinit, int job, const Position* pos, const AnglesStructure* angles);
size_t GetFieldAddr(int32_t isz, int32_t id, int32_t ir, const Position* pos);

double Spacing(double const& x);
bool IsSmallValue(double delta, double ref, bool constThresh);
/** @brief 升序轴中第一个严格大于 target 的索引，超过末点时返回末点；空轴返回 -1。 */
int32_t BinarySearchGT(const Eigen::VectorXd& vec, double target);

bool IsRay(const BeamStructure& beam);
bool IsEigenRay(const BeamStructure& beam);
bool IsArrivals(const BeamStructure& beam);
bool IsIncoherent(const BeamStructure& beam);
bool IsCoherent(const BeamStructure& beam);
bool IsSemiCoherent(const BeamStructure& beam);

bool IsCervenyInfl(const BeamStructure& beam);
bool IsGeometricInfl(const BeamStructure& beam);
bool IsSGBInfl(const BeamStructure& beam);
bool IsCartesianInfl(const BeamStructure& beam);
bool IsRayCenInfl(const BeamStructure& beam);
bool IsHatGeomInfl(const BeamStructure& beam);
bool IsGaussianGeomInfl(const BeamStructure& beam);

std::complex<float> ComplexDoubleToFloat(const std::complex<double>& a);
std::complex<double> ComplexFloatToDouble(const std::complex<float>& a);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_INTERPOLATION_H
