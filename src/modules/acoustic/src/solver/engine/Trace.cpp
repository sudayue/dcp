#include "Trace.h"

#include <algorithm>

namespace dcp::acoustic::engine {

void Reflect2D(
    const EngineParameters& params, Ray2DPoint& oldPoint, Ray2DPoint& newPoint, bool isTop, Vector2d tBdry,
    Vector2d nBdry, double kappa, int& iSegz, int& iSegr, std::complex<double> halfSpaceCp,
    std::complex<double> halfSpaceCs, double halfSpaceDensity
)
{
    double freq = params.freqinfo->freq;
    double omega = 2.0 * kPi * freq;
    SSPOutput sspOut;

    double rm, rn, tg, th, cnjump, csjump;
    Vector2d rayt, rayn, raytTilde, raynTilde;
    std::complex<double> kx, kz, kzP, kzS, kzP2, kzS2, mu, f, g, y2, y4, refl;
    std::complex<double> ch, a, b, d, sb;

    HSInfo hs;
    Matrix<ReflectionCoefficient, 1, Dynamic> refC;

    tg = oldPoint.t.dot(tBdry);
    th = oldPoint.t.dot(nBdry);

    newPoint.numBotBnc = oldPoint.numBotBnc;
    newPoint.numTopBnc = oldPoint.numTopBnc;
    newPoint.x = oldPoint.x;
    newPoint.t = oldPoint.t - 2.0 * th * nBdry;

    EvaluateSSP(oldPoint.x, iSegz, iSegr, *params.ssp, sspOut);

    rayt = sspOut.c.real() * oldPoint.t;
    rayn = Vector2d(-rayt.y(), rayt.x());

    raytTilde = sspOut.c.real() * newPoint.t;
    raynTilde = Vector2d(raytTilde.y(), -raytTilde.x());

    rn = 2 * kappa / pow(sspOut.c.real(), 2) / th;

    Vector2d normalJump(raynTilde.x() - rayn.x(), raynTilde.y() - rayn.y());
    Vector2d rt(raytTilde.x() - rayt.x(), raytTilde.y() - rayt.y());

    cnjump = -sspOut.gradc.dot(normalJump);
    csjump = -sspOut.gradc.dot(rt);

    if (isTop) {
        cnjump = -cnjump;
        rn = -rn;
        hs = params.bdry->top.hs;
        refC = params.reflectionCoef.rTop;

    } else {
        hs = params.bdry->bot.hs;
        refC = params.reflectionCoef.rBot;
    }

    rm = tg / th;
    rn = rn + rm * (2 * cnjump - rm * csjump) / pow(sspOut.c.real(), 2);

    switch (params.beam->beamType.GetBeamCurvatureType()) {
        case BeamOptions::BeamCurvatureKind::kSingle:
            break;
        case BeamOptions::BeamCurvatureKind::kDouble:
            rn = 2.0 * rn;
            break;
        case BeamOptions::BeamCurvatureKind::kZero:
            rn = 0.0;
            break;
    }

    newPoint.c = sspOut.c.real();
    newPoint.tau = oldPoint.tau;
    newPoint.p = oldPoint.p + oldPoint.q * rn;
    newPoint.q = oldPoint.q;

    if (hs.bc == BoundaryCondition::kRigid) {
        newPoint.amp = oldPoint.amp;
        newPoint.phase = oldPoint.phase;
    } else if (hs.bc == BoundaryCondition::kVacuum) {
        newPoint.amp = oldPoint.amp;
        newPoint.phase = oldPoint.phase + kPi;
    } else if (hs.bc == BoundaryCondition::kFile) {
        ReflectionCoefficient rInt;
        rInt.theta = kRadDeg * abs(atan2(th, tg));
        if (rInt.theta > 90)
            rInt.theta = 180.0 - rInt.theta;
        InterpolateReflectionCoefficient(rInt, refC);
        newPoint.amp = oldPoint.amp * rInt.r;
        newPoint.phase = oldPoint.phase + rInt.phi;
    } else if (hs.bc == BoundaryCondition::kHalfSpace || hs.bc == BoundaryCondition::kGrain) {
        kx = omega * tg;
        kz = omega * th;
        if (std::real(halfSpaceCs) > 0.0) {
            kzS2 = pow(kx, 2) - pow(omega / halfSpaceCs, 2);
            kzP2 = pow(kx, 2) - pow(omega / halfSpaceCp, 2);
            kzS = sqrt(kzS2);
            kzP = sqrt(kzP2);
            mu = halfSpaceDensity * pow(halfSpaceCs, 2);

            y2 = ((kzS2 + pow(kx, 2)) * (kzS2 + pow(kx, 2)) - 4.0 * kzS * kzP * pow(kx, 2)) * mu;
            y4 = kzP * (pow(kx, 2) - kzS2);

            f = pow(omega, 2) * y4;
            g = y2;
        } else {
            kzP = sqrt(pow(kx, 2) - pow(omega / halfSpaceCp, 2));
            if (real(kzP) == 0.0 && imag(kzP) < 0.0)
                kzP = -kzP;
            f = kzP;
            g = halfSpaceDensity;
        }
        refl = -(sspOut.rho * f - complex<double>(kImaginaryUnit) * kz * g) /
               (sspOut.rho * f + complex<double>(kImaginaryUnit) * kz * g);
        if (std::abs(refl) < 1.0e-5) {
            newPoint.amp = 0.0;
            newPoint.phase = oldPoint.phase;
        } else {
            newPoint.amp = std::abs(refl) * oldPoint.amp;
            double theta = atan2(refl.imag(), refl.real());
            if (theta < 0.0) {
                theta = theta + 2 * kPi;
            }
            newPoint.phase = oldPoint.phase + theta;

            if (params.beam->beamType.GetBeamShiftType() == BeamOptions::BeamShiftKind::kShift) {
                ch = oldPoint.c / std::conj(halfSpaceCp);
                double co = oldPoint.t(0) * oldPoint.c;
                double si = oldPoint.t(1) * oldPoint.c;
                double ck = omega / oldPoint.c;

                a = 2 * halfSpaceDensity * (1 - pow(abs(ch), 2));
                b = pow(co, 2) - pow(abs(ch), 2);
                d = pow(halfSpaceDensity, 2) * pow(si, 2) + b;
                sb = sqrt(b);
                double cco = pow(co, 2);
                double ssi = pow(si, 2);

                std::complex<double> delta;
                if (si != 0.0) {
                    delta = a * co / si / (ck * sb * d);
                } else {
                    delta = 0.0;
                }

                double pdelta = real(delta) / (oldPoint.c / co);
                std::complex<double> ddelta =
                    -a / (ck * sb * d) - a * cco / ssi / (ck * sb * d) + a * cco / (ck * b * sb * d) -
                    a * co / si / (ck * sb * d * d) * (2 * halfSpaceDensity * halfSpaceDensity * si * co - 2 * co * si);

                double rddelta = -real(ddelta);
                double sddelta = rddelta / abs(rddelta);
                double thetaBot = atan(tBdry(1) / tBdry(0));

                newPoint.x.x() = newPoint.x(0) + real(delta) * cos(thetaBot);

                newPoint.x.y() = newPoint.x(1) + real(delta) * sin(thetaBot);
                newPoint.tau = newPoint.tau + pdelta;
                newPoint.q = newPoint.q + sddelta * rddelta * si * oldPoint.c * oldPoint.p;
            }
        }
    }
}

void InterpolateReflectionCoefficient(ReflectionCoefficient& rInt, Matrix<ReflectionCoefficient, 1, Dynamic>& r)
{
    int iLeft = 1;
    int iRight = r.size();
    double thetaIntr = rInt.theta;

    if (thetaIntr < r(iLeft - 1).theta) {
        rInt.r = 0.0;
        rInt.phi = 0.0;
    } else if (thetaIntr > r(iRight - 1).theta) {
        rInt.r = 0.0;
        rInt.phi = 0.0;
    } else {
        while (iLeft != iRight - 1) {
            int iMid = (iLeft + iRight) / 2;
            if (r(iMid - 1).theta > thetaIntr) {
                iRight = iMid;
            } else {
                iLeft = iMid;
            }
        }

        double alpha = (rInt.theta - r(iLeft - 1).theta) / (r(iRight - 1).theta - r(iLeft - 1).theta);
        rInt.r = (1 - alpha) * r(iLeft - 1).r + alpha * r(iRight - 1).r;
        rInt.phi = (1 - alpha) * r(iLeft - 1).phi + alpha * r(iRight - 1).phi;
    }
}

void Distances2D(
    Vector2d rayx, Vector2d topx, Vector2d botx, Vector2d topn, Vector2d botn, Vector2d& dTop, Vector2d& dBot,
    double& distTop, double& distBot
)
{
    dTop = rayx - topx;
    dBot = rayx - botx;

    distTop = -(topn.x() * dTop.x() + topn.y() * dTop.y());

    distBot = -(botn.x() * dBot.x() + botn.y() * dBot.y());
}

RayTrace::RayTrace(RayID ray, std::complex<float>* pressure, const EngineParameters& params)
    : m_ray(std::move(ray))
    , m_pressure(pressure)
    , m_params(params)
{
    m_reflectedPoint.c = NAN;
}

bool RayTrace::Initialize()
{
    m_source = Vector2d(float(0.0), m_params.pos->sz((m_ray.iSz)));
    SSPOutput sspOut;
    int initialDepthSegment = 0, initialRangeSegment = 0;
    const double& freq = m_params.freqinfo->freq;

    if (m_ray.iSz < 0 || (m_ray.iAlpha >= m_params.angles->nalpha) ||
        (m_ray.iAlpha < 0 && !std::isfinite(m_ray.alpha))) {
        return false;
    }

    if (m_ray.iAlpha >= 0) {
        m_ray.alpha = m_params.angles->alpha(m_ray.iAlpha);
    }
    m_ray.srcDeclAngle = kRadDeg * m_ray.alpha;
    m_ray.srcAzimAngle = NAN;
    EvaluateSSP(m_source, initialDepthSegment, initialRangeSegment, *m_params.ssp, sspOut);

    m_gradient = sspOut.gradc;
    m_influence.rho0 = sspOut.rho;

    int ibp = FindRoot(m_params.sbp->theta, m_ray.srcDeclAngle);
    double s =
        (m_ray.srcDeclAngle - m_params.sbp->theta(ibp)) / (m_params.sbp->theta(ibp + 1) - m_params.sbp->theta(ibp));
    double amp0 = (1 - s) * m_params.sbp->pat(ibp) + s * m_params.sbp->pat(ibp + 1);

    if (m_params.beam->runType == RunMode::kSemiCoherent) {
        amp0 *= sqrt(2.0) * std::abs(std::sin(2 * kPi * freq / sspOut.c.real() * m_source.y() * std::sin(m_ray.alpha)));
    }

    m_point.c = sspOut.c.real();
    m_point.x = m_source;
    m_point.t.x() = std::cos(m_ray.alpha) / sspOut.c.real();
    m_point.t.y() = std::sin(m_ray.alpha) / sspOut.c.real();
    m_point.p = Vector2d(1.0, 0.0);
    m_point.q = Vector2d(0.0, 1.0);
    m_point.tau = std::complex<double>(0.0, 0.0);
    m_point.amp = amp0;
    m_point.phase = 0.0;
    m_point.numTopBnc = 0;
    m_point.numBotBnc = 0;

    if (m_params.beam->beamType.GetBeamType() == BeamOptions::BeamKind::kGeometricCartesian) {
        m_point.q.x() = 0.0;
        m_point.q.y() = 0.0;
    }

    GetTopSeg(m_params, m_point.x.x(), m_topSegment, m_topSegmentRange);
    GetBotSeg(m_params, m_point.x.x(), m_bottomSegment, m_bottomSegmentRange);
    Distances2D(
        m_point.x, m_params.top(m_topSegment).x, m_params.bot(m_bottomSegment).x, m_params.top(m_topSegment).n,
        m_params.bot(m_bottomSegment).n, m_topDisplacement, m_bottomDisplacement, m_beginTopDistance,
        m_beginBottomDistance
    );

    if (IsLong(m_params.atiType)) {
        m_boundary.topCp = m_params.top(m_topSegment).hs.cP;
        m_boundary.topCs = m_params.top(m_topSegment).hs.cS;
        m_boundary.topRho = m_params.top(m_topSegment).hs.rho;
    } else {
        m_boundary.topCp = m_params.bdry->top.hs.cP;
        m_boundary.topCs = m_params.bdry->top.hs.cS;
        m_boundary.topRho = m_params.bdry->top.hs.rho;
    }

    if (IsLong(m_params.btyType)) {
        m_boundary.bottomCp = m_params.bot(m_bottomSegment).hs.cP;
        m_boundary.bottomCs = m_params.bot(m_bottomSegment).hs.cS;
        m_boundary.bottomRho = m_params.bot(m_bottomSegment).hs.rho;
    } else {
        m_boundary.bottomCp = m_params.bdry->bot.hs.cP;
        m_boundary.bottomCs = m_params.bdry->bot.hs.cS;
        m_boundary.bottomRho = m_params.bdry->bot.hs.rho;
    }

    if (m_beginTopDistance <= 0.0 || m_beginBottomDistance <= 0.0) {
        // 原核在边界上或介质外只终止当前声线；其它阵元及最终零声压转换继续完成。
        return false;
    }

    return true;
}
bool RayTrace::Advance()
{
    SSPOutput sspOut;
    Vector2d topnInt, botnInt, toptInt, bottInt;

    m_topReflection = m_bottomReflection = false;

    Step2D(
        m_point, m_nextPoint, m_params.top(m_topSegment).x, m_params.top(m_topSegment).n,
        m_params.bot(m_bottomSegment).x, m_params.bot(m_bottomSegment).n, m_params, m_topSegmentRange,
        m_bottomSegmentRange, m_depthSegment, m_rangeSegment
    );
    if ((m_nextPoint.x.x() < m_topSegmentRange.x()) || (m_nextPoint.x.x() > m_topSegmentRange.y())) {
        GetTopSeg(m_params, m_nextPoint.x.x(), m_topSegment, m_topSegmentRange);

        if (IsLong(m_params.atiType)) {
            m_boundary.topCp = m_params.top(m_topSegment).hs.cP;
            m_boundary.topCs = m_params.top(m_topSegment).hs.cS;
            m_boundary.topRho = m_params.top(m_topSegment).hs.rho;
        } else {
            m_boundary.topCp = m_params.bdry->top.hs.cP;
            m_boundary.topCs = m_params.bdry->top.hs.cS;
            m_boundary.topRho = m_params.bdry->top.hs.rho;
        }
    }

    if ((m_nextPoint.x.x() < m_bottomSegmentRange.x()) || (m_nextPoint.x.x() > m_bottomSegmentRange.y())) {
        GetBotSeg(m_params, m_nextPoint.x.x(), m_bottomSegment, m_bottomSegmentRange);
        if (IsLong(m_params.btyType)) {
            m_boundary.bottomCp = m_params.bot(m_bottomSegment).hs.cP;
            m_boundary.bottomCs = m_params.bot(m_bottomSegment).hs.cS;
            m_boundary.bottomRho = m_params.bot(m_bottomSegment).hs.rho;
        } else {
            m_boundary.bottomCp = m_params.bdry->bot.hs.cP;
            m_boundary.bottomCs = m_params.bdry->bot.hs.cS;
            m_boundary.bottomRho = m_params.bdry->bot.hs.rho;
        }
    }

    Distances2D(
        m_nextPoint.x, m_params.top(m_topSegment).x, m_params.bot(m_bottomSegment).x, m_params.top(m_topSegment).n,
        m_params.bot(m_bottomSegment).n, m_topDisplacement, m_bottomDisplacement, m_endTopDistance, m_endBottomDistance
    );

    if (m_beginTopDistance > 0.0 && m_endTopDistance <= 0.0) {
        m_topReflection = true;
        if (IsCurve(m_params.atiType)) {
            double sss = m_topDisplacement.dot(m_params.top(m_topSegment).t) / m_params.top(m_topSegment).len;
            topnInt.x() =
                (1 - sss) * m_params.top(m_topSegment).noden.x() + +sss * m_params.top(m_topSegment + 1).noden.x();
            topnInt.y() =
                (1 - sss) * m_params.top(m_topSegment).noden.y() + sss * m_params.top(m_topSegment + 1).noden.y();
            toptInt.x() =
                (1 - sss) * m_params.top(m_topSegment).nodet.x() + sss * m_params.top(m_topSegment + 1).nodet.x();
            toptInt.y() =
                (1 - sss) * m_params.top(m_topSegment).nodet.y() + sss * m_params.top(m_topSegment + 1).nodet.y();
        } else {
            toptInt = m_params.top(m_topSegment).t;
            topnInt = m_params.top(m_topSegment).n;
        }

        Reflect2D(
            m_params, m_nextPoint, m_reflectedPoint, true, toptInt, topnInt, m_params.top(m_topSegment).kappa,
            m_depthSegment, m_rangeSegment, m_boundary.topCp, m_boundary.topCs, m_boundary.topRho
        );
        m_reflectedPoint.numTopBnc = m_nextPoint.numTopBnc + 1;
        m_reflectedPoint.numBotBnc = m_nextPoint.numBotBnc;
        Distances2D(
            m_reflectedPoint.x, m_params.top(m_topSegment).x, m_params.bot(m_bottomSegment).x,
            m_params.top(m_topSegment).n, m_params.bot(m_bottomSegment).n, m_topDisplacement, m_bottomDisplacement,
            m_endTopDistance, m_endBottomDistance
        );
    } else if (m_beginBottomDistance > 0.0 && m_endBottomDistance <= 0.0) {
        m_bottomReflection = true;
        if (IsCurve(m_params.btyType)) {
            double sss = m_bottomDisplacement.dot(m_params.bot(m_bottomSegment).t) / m_params.bot(m_bottomSegment).len;
            botnInt.x() =
                (1 - sss) * m_params.bot(m_bottomSegment).noden.x() + sss * m_params.bot(m_bottomSegment + 1).noden.x();
            botnInt.y() =
                (1 - sss) * m_params.bot(m_bottomSegment).noden.y() + sss * m_params.bot(m_bottomSegment + 1).noden.y();
            bottInt.x() =
                (1 - sss) * m_params.bot(m_bottomSegment).nodet.x() + sss * m_params.bot(m_bottomSegment + 1).nodet.x();
            bottInt.y() =
                (1 - sss) * m_params.bot(m_bottomSegment).nodet.y() + sss * m_params.bot(m_bottomSegment + 1).nodet.y();
        } else {
            botnInt = m_params.bot(m_bottomSegment).n;
            bottInt = m_params.bot(m_bottomSegment).t;
        }

        Reflect2D(
            m_params, m_nextPoint, m_reflectedPoint, false, bottInt, botnInt, m_params.bot(m_bottomSegment).kappa,
            m_depthSegment, m_rangeSegment, m_boundary.bottomCp, m_boundary.bottomCs, m_boundary.bottomRho
        );
        m_reflectedPoint.numTopBnc = m_nextPoint.numTopBnc;
        m_reflectedPoint.numBotBnc = m_nextPoint.numBotBnc + 1;
        Distances2D(
            m_reflectedPoint.x, m_params.top(m_topSegment).x, m_params.bot(m_bottomSegment).x,
            m_params.top(m_topSegment).n, m_params.bot(m_bottomSegment).n, m_topDisplacement, m_bottomDisplacement,
            m_endTopDistance, m_endBottomDistance
        );
    }

    return (m_bottomReflection || m_topReflection);
}
bool RayTrace::ShouldTerminate()
{
    if (std::abs(m_point.x.x()) > m_params.beam->box.r || std::abs(m_point.x.y()) > m_params.beam->box.z ||
        m_point.amp < 0.005 || (m_beginTopDistance < 0.0 && m_endTopDistance < 0.0) ||
        (m_beginBottomDistance < 0.0 && m_endBottomDistance < 0.0)) {
        m_steps = m_step + 1;
        return true;
    } else if (m_step >= kMaxRaySteps - 3) {
        m_steps = m_step;
        return true;
    }

    m_beginTopDistance = m_endTopDistance;
    m_beginBottomDistance = m_endBottomDistance;
    return false;
}
bool RayTrace::Accumulate()
{
    bool isInit = Initialize();

    if (!isInit)
        return false;

    InitInfluence(
        m_influence, m_point, m_ray, m_gradient, *m_params.pos, *m_params.angles, *m_params.beam, *m_params.ssp,
        m_params.freqinfo->freq, m_rangeSegment, m_depthSegment
    );

    while (true) {
        if (m_params.shouldStop && m_params.shouldStop()) {
            throw SolverCanceled{};
        }
        bool isRefl = Advance();

        if (!StepInfluence(
                m_point, m_nextPoint, m_influence, m_step, m_pressure, m_params.bdry, m_params.ssp, m_params.pos,
                m_params.beam, m_rangeSegment, m_depthSegment
            )) {
            break;
        }

        ++m_step;
        if (isRefl) {
            if (!StepInfluence(
                    m_nextPoint, m_reflectedPoint, m_influence, m_step, m_pressure, m_params.bdry, m_params.ssp,
                    m_params.pos, m_params.beam, m_rangeSegment, m_depthSegment
                ))
                break;
            m_point = m_reflectedPoint;
            ++m_step;
            m_bounced = true;
        } else {
            m_point = m_nextPoint;
        }

        bool isTerminate = ShouldTerminate();

        if (isTerminate)
            break;
    }

    return m_bounced;
}

int FindRoot(const VectorXd& sbpTheta, double srcDeclAngle)
{
    if (sbpTheta.size() == 0) {
        return 0;
    }
    const auto* upper = std::upper_bound(sbpTheta.data(), sbpTheta.data() + sbpTheta.size(), srcDeclAngle);
    // 保留原核末点及超出末点时回到首区间的规则。
    return upper == sbpTheta.data() + sbpTheta.size() ? 0 : static_cast<int>(upper - sbpTheta.data()) - 1;
}
}  // namespace dcp::acoustic::engine
