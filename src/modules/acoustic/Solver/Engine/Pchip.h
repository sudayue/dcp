#ifndef DCP_ACOUSTIC_ENGINE_PCHIP_H
#define DCP_ACOUSTIC_ENGINE_PCHIP_H

#include <cmath>

#include "Spline.h"

namespace dcp::acoustic::engine {

void PCHIP(VectorXd& x, VectorXcd& y, int n, MatrixXcd& polyCoef, MatrixXcd& csWork);

void HDel(VectorXd& x, VectorXcd& y, int ix, double& h1, double& h2, std::complex<double>& del1,
          std::complex<double>& del2);

std::complex<double> FprimeInteriorCmplx(const std::complex<double>& del1, const std::complex<double>& del2,
                                         const std::complex<double>& fprime);

std::complex<double> FprimeLeftEndCmplx(const std::complex<double>& del1, const std::complex<double>& del2,
                                        const std::complex<double>& fprime);

std::complex<double> FprimeRightEndCmplx(const std::complex<double>& del1, const std::complex<double>& del2,
                                         const std::complex<double>& fprime);

double InteriorDerivative(double del1, double del2, double fprime);

double LeftEndpointDerivative(double del1, double del2, double fprime);

double RightEndpointDerivative(double del1, double del2, double fprime);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_PCHIP_H
