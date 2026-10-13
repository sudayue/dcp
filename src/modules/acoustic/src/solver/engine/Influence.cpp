#include "Influence.h"

#include <cfloat>
#include <limits>

namespace dcp::acoustic::engine {

bool InitInfluence(
    InfluenceRayInfo& inflray, const Ray2DPoint& point0, RayID& rinit, const Vector2d& gradc, const Position& pos,
    const AnglesStructure& angles, const BeamStructure& beam, SSPStructure& ssp, double freq, int& iSegr, int& iSegz
)
{
    bool isGaussian = IsGaussianGeomInfl(beam);

    inflray.init = rinit;
    inflray.freq0 = freq;
    inflray.omega = 2.0 * kPi * freq;
    inflray.c0 = point0.c;
    inflray.xs = point0.x;

    inflray.radMax = (50.0) * point0.c / freq;
    inflray.dalpha = angles.dalpha;

    const double beamWindow = 4.0;
    inflray.beamWindow = isGaussian ? beamWindow : 1.0;
    inflray.iBeamWindow2 = beam.iBeamWindow * beam.iBeamWindow;
    inflray.ratio1 = std::sqrt(std::abs(std::cos(rinit.alpha)));
    if (beam.sourceType == SourceMode::kLine) {
        inflray.ratio1 = 1.0;
    }
    if (isGaussian) {
        inflray.ratio1 /= GaussScaleFactor();
    }
    if (IsCervenyInfl(beam)) {
        inflray.epsilon1 = PickEpsilon(inflray.omega, point0.c, gradc, rinit.alpha, angles.dalpha, beam);
    }

    inflray.rcpQ0 = inflray.dalpha / point0.c;
    inflray.phase = 0.0;

    if (IsSGBInfl(beam)) {
        inflray.qOld = 1.0;
    } else {
        inflray.qOld = QScalar(point0.q);
    }

    if (IsRayCenInfl(beam)) {
        if (IsCervenyInfl(beam)) {
            inflray.rayn1 = Vector2d(0.0, 1.0);
            inflray.rayn2 = Vector2d(NAN, NAN);
            inflray.x = Vector2d(0.0, 0.0);
            inflray.lastValid = false;
        } else {
            inflray.rayn1 = Vector2d(point0.t.y(), -point0.t.x()) * point0.c;
            inflray.rayn2 = Vector2d(NAN, NAN);
            inflray.x = point0.x;
            inflray.lastValid = std::abs(inflray.rayn1.y()) >= 1e-6;
        }
    } else {
        inflray.x = point0.x;
    }

    inflray.kmah = 1;

    if (IsSGBInfl(beam)) {
        inflray.ir = 0;
    } else if (IsGeometricInfl(beam) && IsCartesianInfl(beam)) {
        double r = point0.x.x();
        inflray.ir = BinarySearchGT(pos.rr, r);
        if (point0.t.x() < 0.0 && inflray.ir > 0)
            --inflray.ir;
    }

    if (IsCervenyInfl(beam) && IsCartesianInfl(beam)) {
        std::complex<double> eps0, pB0, qB0;
        ComputeEpsilonPQ(eps0, pB0, qB0, point0, inflray, beam);
        inflray.gamma = ComputeGamma(point0, pB0, qB0, ssp, iSegr, iSegz);
    } else {
        inflray.gamma = 0.0;
    }

    return true;
}

bool StepInfluenceCervenyRayCen(
    const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, std::complex<float>* uAllSources,
    const BdryType* bdry, const Position& pos, const BeamStructure& beam
)
{
    std::complex<double> eps0, eps1, pB0, pB1, qB0, qB1, gamma0, gamma1;

    ComputeEpsilonPQ(eps0, pB0, qB0, point0, inflray, beam);
    ComputeEpsilonPQ(eps1, pB1, qB1, point1, inflray, beam);
    gamma0 = pB0 / qB0;
    gamma1 = pB1 / qB1;

    Vector2d rayn1, dummy;
    rayn1 = Vector2d(point1.t.y(), -point1.t.x()) * point1.c;
    dummy = Vector2d(NAN, NAN);
    if (std::abs(rayn1.y()) < DBL_EPSILON)
        return true;

    if (IsDuplicatePoint(point0, point1, false)) {
        inflray.lastValid = true;
        inflray.x = point1.x;
        inflray.rayn1 = rayn1;
        return true;
    }

    int oldKmah = inflray.kmah;
    BranchCut(qB0, qB1, beam.beamType.GetBeamWidthType(), inflray.kmah);

    for (int iz = 0; iz < pos.nRzPerRange; iz++) {
        double zR = pos.rz[iz];
        for (int image = 1; image <= beam.nimage; ++image) {
            double nA, rA, nB, rB;
            int32_t ir1, ir2;
            ComputeNormalRangeIndex(
                nB, rB, ir2, FlipBeamForImage(point1.x, image, bdry), FlipNormalForImage(rayn1, image), zR, pos
            );
            ComputeNormalRangeIndex(
                nA, rA, ir1, FlipBeamForImage(inflray.x, image, bdry), FlipNormalForImage(inflray.rayn1, image), zR, pos
            );

            if (inflray.lastValid && ir1 < ir2) {
                for (int ir = ir1 + 1; ir <= ir2; ++ir) {
                    double w, n, nSq, c;
                    std::complex<double> q, gamma, tau, contri;
                    w = (pos.rr[ir] - rA) / (rB - rA);
                    q = qB0 + w * (qB1 - qB0);
                    gamma = gamma0 + w * (gamma1 - gamma0);
                    n = nA + w * (nB - nA);
                    nSq = Square(n);

                    if (gamma.imag() > 0.0)
                        continue;
                    if (-0.5 * inflray.omega * gamma.imag() * nSq < inflray.iBeamWindow2) {
                        c = point0.c;
                        tau = point0.tau + w * (point1.tau - point0.tau);
                        contri = inflray.ratio1 * point1.amp * std::sqrt(c * std::abs(eps1) / q) *
                                 std::exp(
                                     -std::complex<double>(0.0, 1.0) *
                                     (inflray.omega * (tau + 0.5 * gamma * nSq) - point1.phase)
                                 );

                        int32_t kmah = oldKmah;
                        BranchCut(qB0, q, beam.beamType.GetBeamWidthType(), kmah);
                        if (kmah < 0)
                            contri = -contri;
                        if (image == 2)
                            contri = -contri;
                        if (!IsCoherent(beam)) {
                            contri = contri * std::conj(contri);
                        }
                        contri *= Hermite(n, inflray.radMax, 2.0 * inflray.radMax);
                        AddToField(uAllSources, ComplexDoubleToFloat(contri), ir, iz, inflray, &pos);
                    }
                }
            }
        }
    }

    inflray.lastValid = true;
    inflray.x = point1.x;
    inflray.rayn1 = rayn1;
    return true;
}

bool StepInfluenceCervenyCart(
    const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, int is,
    std::complex<float>* uAllSources, const BdryType* bdry, SSPStructure& ssp, int& iSegr, int& iSegz,
    const Position& pos, const BeamStructure& beam
)
{
    std::complex<double> eps0, eps1, pB0, pB1, qB0, qB1, gamma0, gamma1;
    double zR;

    ComputeEpsilonPQ(eps0, pB0, qB0, point0, inflray, beam);
    ComputeEpsilonPQ(eps1, pB1, qB1, point1, inflray, beam);

    gamma0 = inflray.gamma;
    gamma1 = ComputeGamma(point1, pB1, qB1, ssp, iSegr, iSegz);
    inflray.gamma = gamma1;

    int32_t oldKmah = inflray.kmah;
    BranchCut(qB0, qB1, beam.beamType.GetBeamWidthType(), inflray.kmah);
    if (is == 0)
        return true;
    if (point1.x.x() > pos.rr[pos.nRr - 1]) {
        return false;
    }
    double rA = point0.x.x();
    double rB = point1.x.x();
    if (IsDuplicatePoint(point0, point1, false))
        return true;

    int32_t irA = RToIR(rA, &pos);
    int32_t irB = RToIR(rB, &pos);

    if (irA >= irB)
        return true;

    for (int32_t ir = irA + 1; ir <= irB; ++ir) {
        double w, c;
        Vector2d x, rayt;
        std::complex<double> q, tau, gamma, cnst;
        w = (pos.rr[ir] - rA) / (rB - rA);
        x = point0.x + w * (point1.x - point0.x);
        rayt = point0.t + w * (point1.t - point0.t);
        c = point0.c + w * (point1.c - point0.c);
        q = qB0 + w * (qB1 - qB0);
        tau = point0.tau + w * (point1.tau - point0.tau);
        gamma = gamma0 + w * (gamma1 - gamma0);

        if (gamma.imag() > 0.0)
            continue;

        cnst = inflray.ratio1 * std::sqrt(c * std::abs(eps0) / q);

        int32_t kmah = oldKmah;
        BranchCut(qB0, q, beam.beamType.GetBeamWidthType(), kmah);
        if (kmah < 0)
            cnst = -cnst;

        for (int32_t iz = 0; iz < pos.nRzPerRange; ++iz) {
            zR = pos.rz[iz];

            std::complex<double> contri = 0.0;
            for (int32_t image = 1; image <= beam.nimage; ++image) {
                double deltaz, polarity;
                if (image == 1) {
                    deltaz = zR - x.y();
                    polarity = 1.0;
                } else if (image == 2) {
                    deltaz = -zR + 2.0 * bdry->top.hs.depth - x.y();
                    polarity = -1.0;
                } else if (image == 3) {
                    deltaz = -zR + 2.0 * bdry->bot.hs.depth - x.y();
                    polarity = 1.0;
                } else {
                    deltaz = polarity = NAN;
                }

                if (inflray.omega * gamma.imag() * Square(deltaz) < inflray.iBeamWindow2) {
                    contri += polarity * point1.amp * Hermite(deltaz, inflray.radMax, 2.0 * inflray.radMax) *
                              std::exp(
                                  -std::complex<double>(0.0, 1.0) *
                                  (inflray.omega * (tau + rayt.y() * deltaz + gamma * Square(deltaz)) - point1.phase)
                              );
                }
            }
            if (IsCoherent(beam)) {
                contri = cnst * contri;
            } else {
                double intensity = std::norm(contri * cnst);
                contri = std::complex<double>(intensity, 0.0);
            }
            AddToField(uAllSources, ComplexDoubleToFloat(contri), ir, iz, inflray, &pos);
        }
    }
    return true;
}

bool InfluenceGeoCore(
    double s, double n1, const Vector2d& dq, const std::complex<double>& dtau, int ir, int iz, const Ray2DPoint& point0,
    const Ray2DPoint& point1, const InfluenceRayInfo& inflray, std::complex<float>* uAllSources, const Position& pos,
    const BeamStructure& beam
)
{
    bool isGaussian = IsGaussianGeomInfl(beam);
    Vector2d qInterp = point0.q + s * dq;
    double qFinal = QScalar(qInterp);

    double n1prime, sigma;
    [[maybe_unused]] double n2prime, sigmaOrig;
    double beamCoordDist;

    sigma = sigmaOrig = std::abs(qFinal * inflray.rcpQ0);
    AdjustSigma(sigma, point0, point1, inflray, beam);
    beamCoordDist = n1prime = n1;

    if (beamCoordDist >= inflray.beamWindow * sigma && !(IsRayCenInfl(beam) && isGaussian)) {
        return false;
    }
    std::complex<double> delay = point0.tau + s * dtau;
    double cfactor = point1.c;
    cfactor = std::sqrt(cfactor);

    double cnst = inflray.ratio1 * cfactor * point1.amp / std::sqrt(std::abs(qFinal));
    double w;
    if (isGaussian) {
        w = std::exp(-0.5 * Square(n1prime / sigma)) * (sigmaOrig / sigma);
    } else {
        w = (sigma - n1prime) / sigma;
    }

    double phaseInt = FinalPhase((isGaussian ? point1 : point0), inflray, qFinal);
    ApplyContribution(uAllSources, cnst, w, inflray.omega, delay, phaseInt, ir, iz, inflray, pos, beam);

    return true;
}

bool StepInfluenceGeoRayCen(
    const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, std::complex<float>* uAllSources,
    const Position* pos, const BeamStructure& beam
)
{
    double phaseq = QScalar(point0.q);
    IncPhaseIfCaustic(inflray, phaseq, true);
    inflray.qOld = phaseq;

    Vector2d dq = point1.q - point0.q;
    std::complex<double> dtau = point1.tau - point0.tau;

    Vector2d rayn1 = Vector2d(point1.t.y(), -point1.t.x()) * point1.c;
    Vector2d rayn2 = Vector2d(NAN, NAN);

    if (IsDuplicatePoint(point0, point1, IsHatGeomInfl(beam))) {
        inflray.lastValid = true;
        inflray.x = point1.x;
        inflray.rayn1 = rayn1;
        inflray.rayn2 = rayn2;
        return true;
    }

    for (int iz = 0; iz < pos->nRzPerRange; iz++) {
        double zR = pos->rz[iz];

        double nA, nB, rA, rB;
        int32_t irA, irB;
        if (!inflray.lastValid) {
            nA = 1e10;
            rA = 1e10;
            irA = 0;
        } else {
            ComputeNormalRangeIndex(nA, rA, irA, inflray.x, inflray.rayn1, zR, *pos);
        }
        ComputeNormalRangeIndex(nB, rB, irB, point1.x, rayn1, zR, *pos);

        if (irA == irB)
            continue;

        int32_t notii = (irB <= irA) ? 0 : 1;
        for (int32_t ir = irA + notii; ir != irB + notii; ir += (notii << 1) - 1) {
            double s = (pos->rr[ir] - rA) / (rB - rA);
            double n1 = std::abs(nA + s * (nB - nA));
            InfluenceGeoCore(s, n1, dq, dtau, ir, iz, point0, point1, inflray, uAllSources, *pos, beam);
        }
    }
    inflray.lastValid = true;
    inflray.x = point1.x;
    inflray.rayn1 = rayn1;
    inflray.rayn2 = rayn2;
    return true;
}

bool StepInfluenceGeoCart(
    const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, std::complex<float>* uAllSources,
    const Position* pos, const BeamStructure* beam
)
{
    double rA = inflray.x.x();
    double rB = point1.x.x();
    Vector2d xRay = point0.x;
    Vector2d rayt = point1.x - point0.x;
    double rlen = rayt.norm();
    if (IsSmallValue(rlen, point1.x.x(), false)) {
        return true;
    }

    rayt /= rlen;

    Vector2d rayn1 = Vector2d(-rayt.y(), rayt.x());

    Vector2d dq = point1.q - point0.q;
    std::complex<double> dtau = point1.tau - point0.tau;
    double phaseq = QScalar(point0.q);
    IncPhaseIfCaustic(inflray, phaseq, true);
    inflray.qOld = phaseq;

    double zmin, zmax;
    double sigma, radiusMax;
    sigma = std::max(std::abs(point0.q.x()), std::abs(point1.q.x())) * inflray.rcpQ0 / std::abs(rayt.x());
    AdjustSigma(sigma, point0, point1, inflray, *beam);
    radiusMax = inflray.beamWindow * sigma;

    if (std::abs(rayt.x()) > float(0.50001)) {
        zmin = std::min(point0.x.y(), point1.x.y()) - radiusMax;
        zmax = std::max(point0.x.y(), point1.x.y()) + radiusMax;
    } else {
        zmin = -DBL_MAX;
        zmax = DBL_MAX;
    }

    while (true) {
        if (pos->rr[inflray.ir] >= std::min(rA, rB) && pos->rr[inflray.ir] < std::max(rA, rB)) {
            Vector2d xRcvr;
            xRcvr.x() = pos->rr[inflray.ir];
            for (int iz = 0; iz < pos->nRzPerRange; ++iz) {
                int tempiz = iz;
                if (beam->gridType == GridMode::kIrregular)
                    tempiz = inflray.ir;

                xRcvr.y() = pos->rz[tempiz];
                if (xRcvr.y() < zmin || xRcvr.y() > zmax)
                    continue;

                Vector2d xRcvrRay = xRcvr - xRay;

                double s = xRcvrRay.dot(rayt) / rlen;

                double n1 = std::abs(xRcvrRay.dot(rayn1));

                InfluenceGeoCore(s, n1, dq, dtau, inflray.ir, iz, point0, point1, inflray, uAllSources, *pos, *beam);
            }
        }

        int32_t irTT;
        if (rB > pos->rr[inflray.ir]) {
            if (inflray.ir >= pos->nRr - 1)
                break;
            irTT = inflray.ir + 1;
            if (pos->rr[irTT] >= rB)
                break;
        } else {
            if (inflray.ir <= 0)
                break;
            irTT = inflray.ir - 1;
            if (pos->rr[irTT] <= rB)
                break;
        }
        inflray.ir = irTT;
    }

    inflray.x = point1.x;
    return true;
}

bool StepInfluenceSgb(
    const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, int32_t is,
    std::complex<float>* uAllSources, const Position* pos, const BeamStructure* beam
)
{
    double w;
    Vector2d x, rayt;
    std::complex<double> tau;
    const double beta = 0.98;
    double a = -4.0 * std::log(beta) / Square(inflray.dalpha);
    double cn = inflray.dalpha * std::sqrt(a / kPi);
    double rA = point0.x.x();

    double rB = point1.x.x();

    double q = point0.q.x();
    IncPhaseIfCaustic(inflray, q, false);
    inflray.qOld = q;

    while (std::abs(rB - rA) > 1.0e3 * Spacing(rA) && rB > pos->rr[inflray.ir]) {
        w = (pos->rr[inflray.ir] - rA) / (rB - rA);
        x = point0.x + w * (point1.x - point0.x);
        rayt = point0.t + w * (point1.t - point0.t);
        q = point0.q.x() + w * (point1.q.x() - point0.q.x());
        tau = point0.tau + w * (point1.tau - point0.tau);

        double sint = ((double)(is + 1) + w) * beam->deltas;

        IncPhaseIfCaustic(inflray, q, false);

        for (int iz = 0; iz < pos->nRzPerRange; ++iz) {
            double deltaz = pos->rz[iz] - x.y();

            double adeltaz = std::abs(deltaz);
            if (adeltaz < inflray.radMax || IsCoherent(*beam)) {
                double cpa =
                    std::abs(deltaz * (rB - rA)) / std::sqrt(Square(rB - rA) + Square(point1.x.y() - point0.x.y()));
                double ds = std::sqrt(Square(deltaz) - Square(cpa));
                double sx1 = sint + ds;
                double thet = std::atan(cpa / sx1);
                std::complex<double> delay = tau + rayt.y() * deltaz;
                double cnst = inflray.ratio1 * cn * point1.amp / std::sqrt(sx1);
                w = std::exp(-a * Square(thet));
                double phaseInt = point1.phase + inflray.phase;
                ApplyContribution(
                    uAllSources, cnst, w, inflray.omega, delay, phaseInt, inflray.ir, iz, inflray, *pos, *beam
                );
            }
        }

        inflray.qOld = q;
        ++inflray.ir;
        if (inflray.ir >= pos->nRr)
            return false;
    }

    return true;
}

bool StepInfluence(
    const Ray2DPoint& point0, const Ray2DPoint& point1, InfluenceRayInfo& inflray, int32_t is,
    std::complex<float>* uAllSources, const BdryType* bdry, SSPStructure* ssp, const Position* pos,
    const BeamStructure* beam, int& iSegr, int& iSegz
)
{
    if (point1.q(0) > 1e15) {
        return false;
    }
    if (IsCervenyInfl(*beam)) {
        if (IsRayCenInfl(*beam)) {
            return StepInfluenceCervenyRayCen(point0, point1, inflray, uAllSources, bdry, *pos, *beam);
        } else {
            return StepInfluenceCervenyCart(
                point0, point1, inflray, is, uAllSources, bdry, *ssp, iSegr, iSegz, *pos, *beam
            );
        }
    } else if (IsSGBInfl(*beam)) {
        return StepInfluenceSgb(point0, point1, inflray, is, uAllSources, pos, beam);
    } else if (IsGeometricInfl(*beam)) {
        if (IsCartesianInfl(*beam)) {
            return StepInfluenceGeoCart(point0, point1, inflray, uAllSources, pos, beam);
        } else {
            return StepInfluenceGeoRayCen(point0, point1, inflray, uAllSources, pos, *beam);
        }
    } else {
        return false;
    }
}

void ApplyContribution(
    std::complex<float>* uAllSources, double cnst, double w, double omega, std::complex<double> delay, double phaseInt,
    int ir, int iz, const InfluenceRayInfo& inflray, const Position& pos, const BeamStructure& beam
)
{
    std::complex<float> dfield;
    if (IsCoherent(beam)) {
        dfield = ComplexDoubleToFloat(cnst * w * std::exp(-1i * (omega * delay - phaseInt)));
    } else {
        double v = cnst * std::exp((omega * delay).imag());
        v = Square(v) * w;
        if (IsGaussianGeomInfl(beam)) {
            v *= GaussScaleFactor();
        }
        dfield = std::complex<float>((float)v, 0.0f);
    }
    AddToField(uAllSources, dfield, ir, iz, inflray, &pos);
}

void AddToField(
    std::complex<float>* uAllSources, const std::complex<float>& dfield, int32_t ir, int32_t iz,
    const InfluenceRayInfo& inflray, const Position* pos
)
{
    size_t base = GetFieldAddr(inflray.init.iSz, iz, ir, pos);
    uAllSources[base] += dfield;
}

void ScalePressure(
    double dalpha, double c, VectorXd& r, std::complex<float>* uSingleSource, int nRz, int nr, double freq,
    const BeamStructure* beam
)
{
    double cnst;

    if (IsCervenyInfl(*beam)) {
        cnst = -dalpha * std::sqrt(freq) / c;
    } else {
        cnst = -1.0;
    }

    if (!IsCoherent(*beam)) {
        for (int irz = 0; irz < nRz; irz++) {
            for (int ir = 0; ir < nr; ir++) {
                size_t addr = irz * nr + ir;
                uSingleSource[addr] = std::complex<double>(std::sqrt(uSingleSource[addr].real()), 0.0f);
            }
        }
    }

    for (int32_t ir = 0; ir < nr; ++ir) {
        double factor;
        if (beam->sourceType == SourceMode::kLine) {
            const float localPi = 3.14159265f;
            factor = (-4.0) * std::sqrt(localPi) * cnst;
        } else {
            if (r[ir] == 0.0f) {
                factor = (0.0);
            } else {
                factor = cnst / (double)std::sqrt(std::abs(r[ir]));
            }
        }

        // complex<float>::operator*=(float) 先窄化系数；几何缩放不可因此制造 Inf/NaN。
        // 此边界不改变原核其它非有限振幅在最终 TL 后处理中的 120 dB 规则。
        if (!std::isfinite(factor) || std::abs(factor) > static_cast<double>(std::numeric_limits<float>::max())) {
            throw std::runtime_error("声压几何缩放系数超出实际 float 运算范围");
        }
        for (int32_t irz = 0; irz < nRz; ++irz) {
            size_t addr = irz * nr + ir;
            uSingleSource[addr] *= (double)factor;
        }
    }
}

bool IsDuplicatePoint(const Ray2DPoint& point0, const Ray2DPoint& point1, bool constThresh)
{
    return IsSmallValue(std::abs(point1.x.x() - point0.x.x()), point1.x.x(), constThresh);
}

int RToIR(double r, const Position* pos)
{
    if (pos->nRr == 1) {
        return 0;
    }
    double temp = (r - pos->rr[0]) / pos->deltaR;
    if (!std::isfinite(temp)) {
        throw std::runtime_error("接收距离索引计算超出有限范围");
    }
    // nRr 与距离轴已由输入合同建立；先保留原索引限幅，再转换，避免大浮点数转 int 的未定义行为。
    temp = std::clamp(temp, 0.0, static_cast<double>(pos->nRr - 1));
    if (std::abs(temp - std::round(temp)) < 1e-6) {
        temp = std::round(temp);
    }
    return static_cast<int>(temp);
}

void AdjustSigma(
    double& sigma, const Ray2DPoint& point0, const Ray2DPoint& point1, const InfluenceRayInfo& inflray,
    const BeamStructure& beam
)
{
    if (!IsGaussianGeomInfl(beam))
        return;

    double lambda = point0.c / inflray.freq0;
    sigma = std::max(sigma, std::min(float(0.2) * inflray.freq0 * point1.tau.real(), kPi * lambda));
}

double GaussScaleFactor()
{
    return std::sqrt(2.0 * kPi);
}

double QScalar(const Vector2d& q)
{
    return q.x();
}
double QScalar(const MatrixXd& q)
{
    return q.determinant();
}

void ComputeNormalRangeIndex(
    double& n, double& r, int& ir, const Vector2d& x, const Vector2d& normal, double zR, const Position& pos
)
{
    n = (zR - x.y()) / normal.y();
    r = x.x() + n * normal.x();
    ir = RToIR(r, &pos);
}

std::complex<double> PickEpsilon(
    double omega, double c, const Vector2d& gradc, double angle, double dangle, const BeamStructure& beam
)
{
    std::complex<double> epsilonOpt;
    double halfwidth;
    double cz;
    switch (beam.beamType.GetBeamType()) {
        case BeamOptions::BeamKind::kCervenyCartesian:
        case BeamOptions::BeamKind::kCervenyRayCentered:
            switch (beam.beamType.GetBeamWidthType()) {
                case BeamOptions::BeamWidthKind::kCerveny:
                case BeamOptions::BeamWidthKind::kNone:
                    throw std::invalid_argument("Cerveny 声束尚未定义该宽度公式");
                case BeamOptions::BeamWidthKind::kSpaceFilling:
                    halfwidth = 2.0 / ((omega / c) * dangle);
                    epsilonOpt = std::complex<double>(0.0, 0.5 * omega * halfwidth * halfwidth);
                    break;
                case BeamOptions::BeamWidthKind::kMinimum:
                    halfwidth = std::sqrt(2.0 * c * 1000.0 * beam.rLoop / omega);
                    epsilonOpt = std::complex<double>(0.0, 0.5 * omega * halfwidth * halfwidth);
                    break;
                case BeamOptions::BeamWidthKind::kWKB:
                    cz = gradc.y();
                    epsilonOpt =
                        (cz == float(0.0)) ? 1.0e10 : (-std::sin(angle) / std::cos(angle * angle)) * c * c / cz;
                    break;
            }
            break;

        case BeamOptions::BeamKind::kGeometricCartesian:
        case BeamOptions::BeamKind::kGeometricRayCentered:
            halfwidth = 2.0 / ((omega / c) * dangle);
            epsilonOpt = std::complex<double>(0.0, 0.5 * omega * halfwidth * halfwidth);
            break;

        case BeamOptions::BeamKind::kGaussianCartesian:
        case BeamOptions::BeamKind::kGaussianRayCentered:
            halfwidth = 2.0 / ((omega / c) * dangle);
            epsilonOpt = std::complex<double>(0.0, 0.5 * omega * halfwidth * halfwidth);
            break;

        case BeamOptions::BeamKind::kGaussianSimple:
            halfwidth = 2.0 / ((omega / c) * dangle);
            epsilonOpt = std::complex<double>(0.0, 0.5 * omega * halfwidth * halfwidth);
            break;
    }
    return epsilonOpt * beam.epsMultiplier;
}

std::complex<double> ComputeGamma(
    const Ray2DPoint& point, const std::complex<double>& pB, const std::complex<double>& qB, SSPStructure& ssp,
    int& iSegr, int& iSegz
)
{
    Vector2d rayt = point.c * point.t;
    Vector2d rayn = Vector2d(rayt.y(), -rayt.x());
    SSPOutput sspout;
    EvaluateSSP(point.x, iSegz, iSegr, ssp, sspout);

    double csq = sspout.c.real() * sspout.c.real();
    double cS = sspout.gradc.dot(rayt);
    double cN = sspout.gradc.dot(rayn);

    double tr = rayt.x();
    double tz = rayt.y();

    if (qB != double(0.0)) {
        return 0.5 * (pB / qB * Square(tr) + float(2.0) * cN / csq * tz * tr - cS / csq * Square(tz));
    } else {
        return 0.0;
    }
}
void ComputeEpsilonPQ(
    std::complex<double>& eps, std::complex<double>& pB, std::complex<double>& qB, const Ray2DPoint& point,
    const InfluenceRayInfo& inflray, const BeamStructure& beam
)
{
    if (beam.beamType.GetBeamWidthType() == BeamOptions::BeamWidthKind::kCerveny) {
        eps = std::complex<double>(0.0, 1.0) * std::abs(point.q.x() / point.q.y());
    } else {
        eps = inflray.epsilon1;
    }
    pB = point.p.x() + eps * point.p.y();
    qB = point.q.x() + eps * point.q.y();
}

Vector2d FlipBeamForImage(const Vector2d& x, int image, const BdryType* bdry)
{
    if (image == 1) {
        return x;
    } else if (image == 2) {
        return Vector2d(x.x(), 2.0 * bdry->top.hs.depth - x.y());
    } else if (image == 3) {
        return Vector2d(x.x(), 2.0 * bdry->bot.hs.depth - x.y());
    } else {
        return Vector2d(NAN, NAN);
    }
}

Vector2d FlipNormalForImage(const Vector2d& rayn, int32_t image)
{
    return Vector2d(rayn.x(), rayn.y() * ((image == 2) ? double(-1.0) : double(1.0)));
}

double FinalPhase(const Ray2DPoint& point, const InfluenceRayInfo& inflray, double q)
{
    double phaseInt = point.phase + inflray.phase;
    if (IsAtCaustic(inflray, q, true)) {
        phaseInt = inflray.phase + kPi / 2.0;
    }
    return phaseInt;
}
bool IsAtCaustic(const InfluenceRayInfo& inflray, double q, bool qleq0)
{
    if (qleq0) {
        return (q <= 0.0 && inflray.qOld > 0.0) || (q >= 0.0 && inflray.qOld < 0.0);
    } else {
        return (q < 0.0 && inflray.qOld >= 0.0) || (q > 0.0 && inflray.qOld <= 0.0);
    }
}

void IncPhaseIfCaustic(InfluenceRayInfo& inflray, double q, bool qleq0)
{
    if (IsAtCaustic(inflray, q, qleq0))
        inflray.phase += kPi / 2.0;
}

void ReceiverAngles(double& rcvrDeclAngle, double& rcvrAzimAngle, const Vector2d& rayt, const InfluenceRayInfo& inflray)
{
    double angleXY = kRadDeg * std::atan2(rayt.y(), rayt.x());
    rcvrDeclAngle = angleXY;
    rcvrAzimAngle = inflray.init.srcAzimAngle;
}

double Hermite(double x, double x1, double x2)
{
    double ax, u;

    ax = std::abs(x);

    if (ax <= x1) {
        return 1.0;
    } else if (ax >= x2) {
        return 0.0;
    } else {
        u = (ax - x1) / (x2 - x1);
        return (1.0 + 2.0 * u) * std::pow((1.0 - u), 2);
    }
}

void BranchCut(std::complex<double> q1C, std::complex<double> q2C, BeamOptions::BeamWidthKind beamWidthKind, int& kmah)
{
    double q1 = std::real(q1C);
    double q2 = std::real(q2C);

    if (beamWidthKind == BeamOptions::BeamWidthKind::kWKB) {
        if ((q1 < 0.0 && q2 >= 0.0) || (q1 > 0.0 && q2 <= 0.0)) {
            kmah = -kmah;
        }
    } else {
        if (std::real(q2C) < 0.0) {
            double q1 = std::imag(q1C);
            double q2 = std::imag(q2C);
            if ((q1 < 0.0 && q2 >= 0.0) || (q1 > 0.0 && q2 <= 0.0)) {
                kmah = -kmah;
            }
        }
    }
}
}  // namespace dcp::acoustic::engine
