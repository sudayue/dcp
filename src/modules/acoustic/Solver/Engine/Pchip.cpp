#include "Pchip.h"

namespace dcp::acoustic::engine {

void PCHIP(VectorXd& x, VectorXcd& y, int n, MatrixXcd& polyCoef, MatrixXcd& csWork)
{
    int ix, iBCBeg, iBCEnd;
    double h, h1, h2;
    std::complex<double> del1, del2, f1, f2, f1prime, f2prime, fprimeT;

    if (n == 2) {
        polyCoef(0, 0) = y(0);
        polyCoef(1, 0) = (y(1) - y(0)) / (x(1) - x(0));
        polyCoef(2, 0) = std::complex<double>(0.0, 0.0);
        polyCoef(3, 0) = std::complex<double>(0.0, 0.0);
    } else {
        for (ix = 0; ix < n; ++ix) {
            polyCoef(0, ix) = y(ix);
        }
        HDel(x, y, 2, h1, h2, del1, del2);
        fprimeT = ((2.0 * h1 + h2) * del1 - h1 * del2) / (h1 + h2);
        polyCoef(1, 0) = FprimeLeftEndCmplx(del1, del2, fprimeT);
        HDel(x, y, n - 1, h1, h2, del1, del2);
        fprimeT = (-h2 * del1 + (h1 + 2.0 * h2) * del2) / (h1 + h2);
        polyCoef(1, n - 1) = FprimeRightEndCmplx(del1, del2, fprimeT);
        iBCBeg = 1;
        iBCEnd = 1;
        csWork.col(0) = polyCoef.col(0);
        csWork(1, 0) = polyCoef(1, 0);
        csWork(1, n - 1) = polyCoef(1, n - 1);
        CSpline(x, csWork, n, iBCBeg, iBCEnd);
        for (ix = 1; ix < n - 1; ++ix) {
            HDel(x, y, ix, h1, h2, del1, del2);
            polyCoef(1, ix) = FprimeInteriorCmplx(del1, del2, csWork(1, ix));
        }
        for (ix = 0; ix < n - 1; ++ix) {
            h = x(ix + 1) - x(ix);
            f1 = polyCoef(0, ix);
            f2 = polyCoef(0, ix + 1);
            f1prime = polyCoef(1, ix);
            f2prime = polyCoef(1, ix + 1);
            polyCoef(2, ix) = (3.0 * (f2 - f1) - h * (2.0 * f1prime + f2prime)) / (h * h);
            polyCoef(3, ix) = (h * (f1prime + f2prime) - 2.0 * (f2 - f1)) / (h * h * h);
        }
    }
}

void HDel(VectorXd& x, VectorXcd& y, int ix, double& h1, double& h2, std::complex<double>& del1,
          std::complex<double>& del2)
{
    h1 = x(ix) - x(ix - 1);
    h2 = x(ix + 1) - x(ix);
    del1 = (y(ix) - y(ix - 1)) / h1;
    del2 = (y(ix + 1) - y(ix)) / h2;
}

std::complex<double> FprimeInteriorCmplx(const std::complex<double>& del1, const std::complex<double>& del2,
                                         const std::complex<double>& fprime)
{
    double fprimeR = InteriorDerivative(std::real(del1), std::real(del2), std::real(fprime));
    double fprimeI = InteriorDerivative(std::imag(del1), std::imag(del2), std::imag(fprime));

    return std::complex<double>(fprimeR, fprimeI);
}

std::complex<double> FprimeLeftEndCmplx(const std::complex<double>& del1, const std::complex<double>& del2,
                                        const std::complex<double>& fprime)
{
    double fprimeR = LeftEndpointDerivative(std::real(del1), std::real(del2), std::real(fprime));
    double fprimeI = LeftEndpointDerivative(std::imag(del1), std::imag(del2), std::imag(fprime));

    return std::complex<double>(fprimeR, fprimeI);
}

std::complex<double> FprimeRightEndCmplx(const std::complex<double>& del1, const std::complex<double>& del2,
                                         const std::complex<double>& fprime)
{
    double fprimeR = RightEndpointDerivative(std::real(del1), std::real(del2), std::real(fprime));
    double fprimeI = RightEndpointDerivative(std::imag(del1), std::imag(del2), std::imag(fprime));

    return std::complex<double>(fprimeR, fprimeI);
}

double InteriorDerivative(double del1, double del2, double fprime)
{
    double interiorDerivative;

    if (del1 * del2 > 0.0) {
        if (del1 > 0.0) {
            interiorDerivative = std::min(std::max(fprime, 0.0), 3.0 * std::min(del1, del2));
        } else {
            interiorDerivative = std::max(std::min(fprime, 0.0), 3.0 * std::max(del1, del2));
        }
    } else {
        interiorDerivative = 0.0;
    }

    return interiorDerivative;
}

double LeftEndpointDerivative(double del1, double del2, double fprime)
{
    double leftEndpointDerivative = fprime;

    if (del1 * fprime <= 0.0) {
        leftEndpointDerivative = 0.0;
    } else if ((del1 * del2 <= 0.0) && (std::abs(fprime) > std::abs(3.0 * del1))) {
        leftEndpointDerivative = 3.0 * del1;
    }

    return leftEndpointDerivative;
}

double RightEndpointDerivative(double del1, double del2, double fprime)
{
    double rightEndpointDerivative = fprime;

    if (del2 * fprime <= 0.0) {
        rightEndpointDerivative = 0.0;
    } else if ((del1 * del2 <= 0.0) && (std::abs(fprime) > std::abs(3.0 * del2))) {
        rightEndpointDerivative = 3.0 * del2;
    }

    return rightEndpointDerivative;
}

}  // namespace dcp::acoustic::engine
