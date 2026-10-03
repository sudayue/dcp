#include "Spline.h"

namespace dcp::acoustic::engine {

void CSpline(VectorXd& tau, MatrixXcd& c, int n, int ibcbeg, int ibcend)
{
    int l = n - 1;
    std::complex<double> g, dtau, divdF1, divdF3;

    for (int m = 1; m < n; ++m) {
        c(2, m) = tau(m) - tau(m - 1);
        c(3, m) = (c(0, m) - c(0, m - 1)) / c(2, m);
    }

    if (ibcbeg == 0) {
        if (n > 2) {
            c(3, 0) = c(2, 2);
            c(2, 0) = c(2, 1) + c(2, 2);
            c(1, 0) = ((c(2, 1) + 2.0 * c(2, 0)) * c(3, 1) * c(2, 2) + Square(c(2, 1)) * c(3, 2)) / c(2, 0);
        } else {
            c(3, 0) = std::complex<double>(1.0, 0.0);
            c(2, 0) = std::complex<double>(1.0, 0.0);
            c(1, 0) = 2.0 * c(3, 1);
        }
    } else if (ibcbeg == 1) {
        c(3, 0) = std::complex<double>(1.0, 0.0);
        c(2, 0) = std::complex<double>(0.0, 0.0);
    } else if (ibcbeg == 2) {
        c(3, 0) = std::complex<double>(2.0, 0.0);
        c(2, 0) = std::complex<double>(1.0, 0.0);
        c(1, 0) = 3.0 * c(3, 1) - c(1, 0) * c(2, 1) / 2.0;
    }

    for (int m = 1; m < l; ++m) {
        g = -c(2, m + 1) / c(3, m - 1);
        c(1, m) = g * c(1, m - 1) + 3.0 * (c(2, m) * c(3, m + 1) + c(2, m + 1) * c(3, m));
        c(3, m) = g * c(2, m - 1) + 2.0 * (c(2, m) + c(2, m + 1));
    }

    if (ibcend != 1) {
        if (ibcend == 0) {
            if ((n == 2 && ibcbeg == 0)) {
                c(1, n - 1) = c(3, n - 1);
            } else if ((n == 3 && ibcbeg == 0) || n == 2) {
                c(1, n - 1) = 2.0 * c(3, n - 1);
                c(3, n - 1) = complex<double>(1.0, 0.0);
                g = -1.0 / c(3, n - 2);
            } else {
                g = c(2, n - 2) + c(2, n - 1);
                c(1, n - 1) = ((c(2, n - 1) + 2.0 * g) * c(3, n - 1) * c(2, n - 2) +
                               Square(c(2, n - 1)) * (c(0, n - 2) - c(0, n - 3)) / c(2, n - 2)) /
                              g;
                g = -g / c(3, n - 2);
                c(3, n - 1) = c(2, n - 2);
            }
        } else if (ibcend == 2) {
            c(1, n - 1) = 3.0 * c(3, n - 1) + c(1, n - 1) * c(2, n - 1) / 2.0;
            c(3, n - 1) = 2.0;
            g = -1.0 / c(3, n - 2);
        }

        if (ibcbeg > 0 || n > 2) {
            c(3, n - 1) = g * c(2, n - 2) + c(3, n - 1);
            c(1, n - 1) = (g * c(1, n - 2) + c(1, n - 1)) / c(3, n - 1);
        }
    }

    for (int j = l - 1; j >= 0; --j) {
        c(1, j) = (c(1, j) - c(2, j) * c(1, j + 1)) / c(3, j);
    }

    for (int i = 1; i < n; ++i) {
        dtau = c(2, i);
        divdF1 = (c(0, i) - c(0, i - 1)) / dtau;
        divdF3 = c(1, i - 1) + c(1, i) - 2.0 * divdF1;
        c(2, i - 1) = 2.0 * (divdF1 - c(1, i - 1) - divdF3) / dtau;
        c(3, i - 1) = divdF3 / dtau * (6.0 / dtau);
    }

    c(2, n - 1) = c(2, l - 1) + (tau(n - 1) - tau(l - 1)) * c(3, l - 1);

    c(3, n - 1) = std::complex<double>(0.0, 0.0);
    for (int i = 0; i < l; ++i) {
        dtau = tau(i + 1) - tau(i);
        c(3, n - 1) += dtau * (c(0, i) + dtau * (c(1, i) / 2.0 + dtau * (c(2, i) / 6.0 + dtau * c(3, i) / 24.0)));
    }
    c(3, n - 1) /= (tau(n - 1) - tau(0));
}

void SplineALL(MatrixXcd& c, int& iSegz, double& h, std::complex<double>& f, std::complex<double>& fx,
               std::complex<double>& fxx)
{
    const double half = 0.5;
    const double sixth = 1.0 / 6.0;

    f = c(0, iSegz) + h * (c(1, iSegz) + h * (half * c(2, iSegz) + sixth * h * c(3, iSegz)));
    fx = c(1, iSegz) + h * (c(2, iSegz) + h * half * c(3, iSegz));
    fxx = c(2, iSegz) + h * c(3, iSegz);
}
}  // namespace dcp::acoustic::engine
