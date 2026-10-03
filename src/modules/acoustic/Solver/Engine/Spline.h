#ifndef DCP_ACOUSTIC_ENGINE_SPLINE_H
#define DCP_ACOUSTIC_ENGINE_SPLINE_H

#include "EngineParameters.h"

namespace dcp::acoustic::engine {
#pragma once

void CSpline(VectorXd& tau, MatrixXcd& c, int n, int ibcbeg, int ibcend);
std::complex<double> Spline(const std::complex<double>* c, double h);
std::complex<double> Splinex(const std::complex<double>* c, double h);
std::complex<double> Splinexx(const std::complex<double>* c, double h);
void SplineALL(MatrixXcd& c, int& iSegz, double& h, std::complex<double>& f, std::complex<double>& fx,
               std::complex<double>& fxx);
}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_SPLINE_H
