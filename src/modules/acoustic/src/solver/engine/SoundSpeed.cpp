#include "SoundSpeed.h"

#include "Attenuation.h"

namespace dcp::acoustic::engine {

void EvaluateSSP(const Vector2d& x, int& iSegz, int& iSegr, SSPStructure& ssp, SSPOutput& sspOut)
{
    switch (ssp.type) {
        case SspMode::kN2Linear:
            N2Linear(x, iSegz, ssp, sspOut);
            break;
        case SspMode::kLinear:
            CLinear(x, iSegz, ssp, sspOut);
            break;
        case SspMode::kPchip:
            CPchip(x, iSegz, ssp, sspOut);
            break;
        case SspMode::kCubic:
            CCubic(x, iSegz, ssp, sspOut);
            break;
        case SspMode::kQuad:
            Quad(x, iSegz, iSegr, ssp, sspOut);
            break;

        case SspMode::kAnalytic:
            throw std::invalid_argument("未支持解析声速公式");
        default:

            break;
    }
}

void N2Linear(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut)
{
    double w;

    if (x.y() < ssp.z(iSegz) || x.y() > ssp.z(iSegz + 1)) {
        for (int iz = 1; iz < ssp.nPts; ++iz) {
            if (x.y() < ssp.z(iz)) {
                iSegz = iz - 1;
                break;
            }
        }
    }

    w = (x(1) - ssp.z(iSegz)) / (ssp.z(iSegz + 1) - ssp.z(iSegz));
    sspOut.rho = (1.0 - w) * ssp.rho(iSegz) + w * ssp.rho(iSegz + 1);

    std::complex<double> c;
    if (ssp.c(iSegz) == ssp.c(iSegz + 1)) {
        // 常量段保持原值，避免平方/开方的舍入改变射线的分段边界选择。
        c = ssp.c(iSegz);
    } else {
        c = 1.0 / sqrt((1.0 - w) * ssp.n2(iSegz) + w * ssp.n2(iSegz + 1));
    }
    sspOut.c = c;
    sspOut.gradc(0) = 0.0;
    sspOut.gradc(1) = -0.5 * real(c) * real(c) * real(c) * std::real(ssp.n2z(iSegz));
    sspOut.crr = 0.0;
    sspOut.crz = 0.0;
    sspOut.czz = 3.0 * Square(sspOut.gradc(1)) / real(c);
}

void CLinear(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut)
{
    double w;
    if (x(1) < ssp.z(iSegz) || x(1) > ssp.z(iSegz + 1)) {
        for (int iz = 1; iz < ssp.nPts; ++iz) {
            if (x(1) < ssp.z(iz)) {
                iSegz = iz - 1;
                break;
            }
        }
    }

    w = (x(1) - ssp.z(iSegz)) / (ssp.z(iSegz + 1) - ssp.z(iSegz));
    sspOut.rho = (1.0 - w) * ssp.rho(iSegz) + w * ssp.rho(iSegz + 1);

    std::complex<double> c = ssp.c(iSegz) + (x(1) - ssp.z(iSegz)) * ssp.cz(iSegz);
    sspOut.c = c;
    sspOut.gradc(0) = 0.0;
    sspOut.gradc(1) = std::real(ssp.cz(iSegz));
    sspOut.crr = 0.0;
    sspOut.crz = 0.0;
    sspOut.czz = 0.0;
}

void CPchip(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut)
{
    double xt;
    std::complex<double> cCmplx;

    if (x(1) < ssp.z(iSegz) || x(1) > ssp.z(iSegz + 1)) {
        for (int iz = 1; iz < ssp.nPts; ++iz) {
            if (x(1) < ssp.z(iz)) {
                iSegz = iz - 1;
                break;
            }
        }
    }

    xt = x(1) - ssp.z(iSegz);
    cCmplx = ssp.cCoef(0, iSegz) + (ssp.cCoef(1, iSegz) + (ssp.cCoef(2, iSegz) + ssp.cCoef(3, iSegz) * xt) * xt) * xt;

    sspOut.c = cCmplx;
    sspOut.gradc(0) = 0.0;
    sspOut.gradc(1) =
        std::real(ssp.cCoef(1, iSegz) + (2.0 * ssp.cCoef(2, iSegz) + 3.0 * ssp.cCoef(3, iSegz) * xt) * xt);

    sspOut.crr = 0.0;
    sspOut.crz = 0.0;
    sspOut.czz = real(2.0 * ssp.cCoef(2, iSegz) + 6.0 * ssp.cCoef(3, iSegz) * xt);

    double w = (x(1) - ssp.z(iSegz)) / (ssp.z(iSegz + 1) - ssp.z(iSegz));
    sspOut.rho = (1.0 - w) * ssp.rho(iSegz) + w * ssp.rho(iSegz + 1);
}

void CCubic(const Vector2d& x, int& iSegz, SSPStructure& ssp, SSPOutput& sspOut)
{
    double hSpline;
    std::complex<double> cCmplx, czCmplx, czzCmplx;

    if (x(1) < ssp.z(iSegz) || x(1) > ssp.z(iSegz + 1)) {
        for (int iz = 1; iz < ssp.nPts; ++iz) {
            if (x(1) < ssp.z(iz)) {
                iSegz = iz - 1;
                break;
            }
        }
    }

    hSpline = x(1) - ssp.z(iSegz);
    SplineALL(ssp.cSpline, iSegz, hSpline, cCmplx, czCmplx, czzCmplx);

    sspOut.c = cCmplx;
    sspOut.gradc(0) = 0.0;
    sspOut.gradc(1) = czCmplx.real();
    sspOut.crr = 0.0;
    sspOut.crz = 0.0;
    sspOut.czz = czzCmplx.real();

    double w = (x(1) - ssp.z(iSegz)) / (ssp.z(iSegz + 1) - ssp.z(iSegz));
    sspOut.rho = (1.0 - w) * ssp.rho(iSegz) + w * ssp.rho(iSegz + 1);
}

void Quad(const Vector2d& x, int& iSegz, int& iSegr, SSPStructure& ssp, SSPOutput& sspOut)
{
    double c1, c2, cz1, cz2, cr, cz, s1, s2, deltaR, deltaZ;

    if (x(1) < ssp.z(iSegz) || x(1) > ssp.z(iSegz + 1)) {
        for (int iz = 1; iz < ssp.nPts; ++iz) {
            if (x(1) < ssp.z(iz)) {
                iSegz = iz - 1;
                break;
            }
        }
    }

    // 原 Quad 在完整末区间继续计算；只约束可索引区间，不钳位实际坐标或改插值表达式。
    if (x(0) <= ssp.seg.r(0)) {
        iSegr = 0;
    } else if (x(0) >= ssp.seg.r(ssp.nr - 1)) {
        iSegr = ssp.nr - 2;
    }

    if (x(0) < ssp.seg.r(iSegr) || x(0) >= ssp.seg.r(iSegr + 1)) {
        for (int iSegT = 1; iSegT < ssp.nr; ++iSegT) {
            if (x(0) < ssp.seg.r(iSegT)) {
                iSegr = iSegT - 1;
                break;
            }
        }
    }

    cz1 = ssp.czMat(iSegz, iSegr);
    cz2 = ssp.czMat(iSegz, iSegr + 1);

    s2 = x(1) - ssp.z(iSegz);
    deltaZ = ssp.z(iSegz + 1) - ssp.z(iSegz);

    c1 = ssp.cMat(iSegz, iSegr) + s2 * cz1;
    c2 = ssp.cMat(iSegz, iSegr + 1) + s2 * cz2;

    deltaR = ssp.seg.r(iSegr + 1) - ssp.seg.r(iSegr);
    s1 = (x(0) - ssp.seg.r(iSegr)) / deltaR;
    s1 = std::min(s1, 1.0);
    s1 = std::max(s1, 0.0);

    double c = c1;
    if (c1 != c2) {
        c = (1.0 - s1) * c1 + s1 * c2;
    }

    s2 = s2 / deltaZ;
    double cimag = imag((1.0 - s2) * ssp.c(iSegz) + s2 * ssp.c(iSegz + 1));

    cz = (1.0 - s1) * cz1 + s1 * cz2;

    cr = (c2 - c1) / deltaR;

    sspOut.c = std::complex<double>(c, cimag);
    sspOut.gradc(0) = cr;
    sspOut.gradc(1) = cz;
    sspOut.crr = 0.0;
    sspOut.crz = (cz2 - cz1) / deltaR;
    sspOut.czz = 0.0;

    double w = (x(1) - ssp.z(iSegz)) / (ssp.z(iSegz + 1) - ssp.z(iSegz));
    sspOut.rho = (1.0 - w) * ssp.rho(iSegz) + w * ssp.rho(iSegz + 1);
}

void PrepareSoundSpeed(EngineParameters& params)
{
    auto& ssp = params.ssp;
    ssp->c.resize(ssp->nPts);
    ssp->cz.resize(ssp->nPts);

    for (int iz = 0; iz < ssp->nPts; ++iz) {
        ssp->c(iz) = ComplexSoundSpeed(ssp->alphaR(iz), ssp->alphaI(iz), params.freqinfo->freq, ssp->attenUnit);
        if (iz > 0) {
            ssp->cz[iz - 1] = (ssp->c[iz] - ssp->c[iz - 1]) / (ssp->z[iz] - ssp->z[iz - 1]);
        }
    }
    ssp->cz[ssp->nPts - 1] = std::complex<double>(NAN, NAN);

    switch (ssp->type) {
        case SspMode::kN2Linear: {
            ssp->n2.resize(ssp->nPts);
            ssp->n2z.resize(ssp->nPts);

            for (int i = 0; i < ssp->nPts; i++) {
                ssp->n2[i] = 1.0 / Square(ssp->c[i]);
            }

            for (int32_t iz = 1; iz < ssp->nPts; ++iz) {
                ssp->n2z[iz - 1] = (ssp->n2[iz] - ssp->n2[iz - 1]) / (ssp->z[iz] - ssp->z[iz - 1]);
            }
            break;
        }

        case SspMode::kPchip: {
            ssp->cCoef.resize(4, ssp->nPts);
            ssp->csWork.resize(4, ssp->nPts);
            PCHIP(ssp->z, ssp->c, ssp->nPts, ssp->cCoef, ssp->csWork);

        } break;
        case SspMode::kCubic: {
            ssp->cSpline.resize(4, ssp->nPts);

            for (int i = 0; i < ssp->c.size(); ++i) {
                ssp->cSpline(0, i) = ssp->c(i);
            }

            int iBCBeg = 0;
            int iBCEnd = 0;
            CSpline(ssp->z, ssp->cSpline, ssp->nPts, iBCBeg, iBCEnd);
        } break;

        case SspMode::kQuad: {
            ssp->czMat.resize(ssp->nPts - 1, ssp->nr);

            for (int32_t iSegt = 0; iSegt < ssp->nr; ++iSegt) {
                for (int32_t iz2 = 1; iz2 < ssp->nPts; ++iz2) {
                    double deltaZ = ssp->z(iz2) - ssp->z(iz2 - 1);
                    ssp->czMat((iz2 - 1), iSegt) = (ssp->cMat(iz2, iSegt) - ssp->cMat((iz2 - 1), iSegt)) / deltaZ;
                }
            }
        } break;

        case SspMode::kLinear: {
        } break;
        case SspMode::kAnalytic: {
        } break;
        default:
            break;
    }
}

}  // namespace dcp::acoustic::engine
