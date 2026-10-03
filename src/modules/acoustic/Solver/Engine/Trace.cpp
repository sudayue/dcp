#include "Trace.h"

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

bool RayInit(
    RayID& rInit, Vector2d& xs, Ray2DPoint& point0, Vector2d& gradc, double& rho, int& isegTop, int& isegBot,
    Vector2d& rTopSeg, Vector2d& rBotSeg, Vector2d& dEndTop, Vector2d& dEndBot, double& distBegTop, double& distBegBot,
    const EngineParameters& params, BoundaryState& boundaryState
)
{
    xs = Vector2d(float(0.0), params.pos->sz((rInit.iSz)));
    SSPOutput sspOut;
    int iSegz = 0, iSegR = 0;
    const double& freq = params.freqinfo->freq;

    if (rInit.iSz < 0 || (rInit.iAlpha >= params.angles->nalpha) || (rInit.iAlpha < 0 && !std::isfinite(rInit.alpha))) {
        return false;
    }

    if (rInit.iAlpha >= 0) {
        rInit.alpha = params.angles->alpha(rInit.iAlpha);
    }
    rInit.srcDeclAngle = kRadDeg * rInit.alpha;
    rInit.srcAzimAngle = NAN;
    EvaluateSSP(xs, iSegz, iSegR, *params.ssp, sspOut);

    gradc = sspOut.gradc;
    rho = sspOut.rho;

    int ibp = FindRoot(params.sbp->theta, rInit.srcDeclAngle);
    double s = (rInit.srcDeclAngle - params.sbp->theta(ibp)) / (params.sbp->theta(ibp + 1) - params.sbp->theta(ibp));
    double amp0 = (1 - s) * params.sbp->pat(ibp) + s * params.sbp->pat(ibp + 1);

    if (params.beam->runType == RunMode::kSemiCoherent) {
        amp0 *= sqrt(2.0) * std::abs(std::sin(2 * kPi * freq / sspOut.c.real() * xs.y() * std::sin(rInit.alpha)));
    }

    point0.c = sspOut.c.real();
    point0.x = xs;
    point0.t.x() = std::cos(rInit.alpha) / sspOut.c.real();
    point0.t.y() = std::sin(rInit.alpha) / sspOut.c.real();
    point0.p = Vector2d(1.0, 0.0);
    point0.q = Vector2d(0.0, 1.0);
    point0.tau = std::complex<double>(0.0, 0.0);
    point0.amp = amp0;
    point0.phase = 0.0;
    point0.numTopBnc = 0;
    point0.numBotBnc = 0;

    if (params.beam->beamType.GetBeamType() == BeamOptions::BeamKind::kGeometricCartesian) {
        point0.q.x() = 0.0;
        point0.q.y() = 0.0;
    }

    GetTopSeg(params, point0.x.x(), isegTop, rTopSeg);
    GetBotSeg(params, point0.x.x(), isegBot, rBotSeg);
    Distances2D(
        point0.x, params.top(isegTop).x, params.bot(isegBot).x, params.top(isegTop).n, params.bot(isegBot).n, dEndTop,
        dEndBot, distBegTop, distBegBot
    );

    if (IsLong(params.atiType)) {
        boundaryState.topCp = params.top(isegTop).hs.cP;
        boundaryState.topCs = params.top(isegTop).hs.cS;
        boundaryState.topRho = params.top(isegTop).hs.rho;
    } else {
        boundaryState.topCp = params.bdry->top.hs.cP;
        boundaryState.topCs = params.bdry->top.hs.cS;
        boundaryState.topRho = params.bdry->top.hs.rho;
    }

    if (IsLong(params.btyType)) {
        boundaryState.bottomCp = params.bot(isegBot).hs.cP;
        boundaryState.bottomCs = params.bot(isegBot).hs.cS;
        boundaryState.bottomRho = params.bot(isegBot).hs.rho;
    } else {
        boundaryState.bottomCp = params.bdry->bot.hs.cP;
        boundaryState.bottomCs = params.bdry->bot.hs.cS;
        boundaryState.bottomRho = params.bdry->bot.hs.rho;
    }

    if (distBegTop <= 0.0 || distBegBot <= 0.0) {
        throw std::runtime_error("Trace 数值计算出现无效状态");

        return false;
    }

    return true;
}

bool RayUpdate(
    Ray2DPoint& oldPoint, Ray2DPoint& newPoint, Ray2DPoint& newNewPoint, int& isegTop, int& isegBot, Vector2d& rTopSeg,
    Vector2d& rBotSeg, Vector2d& dEndTop, Vector2d& dEndBot, double& distBegTop, double& distBegBot, double& distEndTop,
    double& distEndBot, int& iSegz, int& iSegr, bool& isTopRefl, bool& isBotRefl, const EngineParameters& params,
    BoundaryState& boundaryState
)
{
    SSPOutput sspOut;
    Vector2d topnInt, botnInt, toptInt, bottInt;

    isTopRefl = isBotRefl = false;

    Step2D(
        oldPoint, newPoint, params.top(isegTop).x, params.top(isegTop).n, params.bot(isegBot).x, params.bot(isegBot).n,
        params, rTopSeg, rBotSeg, iSegz, iSegr
    );
    if ((newPoint.x.x() < rTopSeg.x()) || (newPoint.x.x() > rTopSeg.y())) {
        GetTopSeg(params, newPoint.x.x(), isegTop, rTopSeg);

        if (IsLong(params.atiType)) {
            boundaryState.topCp = params.top(isegTop).hs.cP;
            boundaryState.topCs = params.top(isegTop).hs.cS;
            boundaryState.topRho = params.top(isegTop).hs.rho;
        } else {
            boundaryState.topCp = params.bdry->top.hs.cP;
            boundaryState.topCs = params.bdry->top.hs.cS;
            boundaryState.topRho = params.bdry->top.hs.rho;
        }
    }

    if ((newPoint.x.x() < rBotSeg.x()) || (newPoint.x.x() > rBotSeg.y())) {
        GetBotSeg(params, newPoint.x.x(), isegBot, rBotSeg);
        if (IsLong(params.btyType)) {
            boundaryState.bottomCp = params.bot(isegBot).hs.cP;
            boundaryState.bottomCs = params.bot(isegBot).hs.cS;
            boundaryState.bottomRho = params.bot(isegBot).hs.rho;
        } else {
            boundaryState.bottomCp = params.bdry->bot.hs.cP;
            boundaryState.bottomCs = params.bdry->bot.hs.cS;
            boundaryState.bottomRho = params.bdry->bot.hs.rho;
        }
    }

    Distances2D(
        newPoint.x, params.top(isegTop).x, params.bot(isegBot).x, params.top(isegTop).n, params.bot(isegBot).n, dEndTop,
        dEndBot, distEndTop, distEndBot
    );

    if (distBegTop > 0.0 && distEndTop <= 0.0) {
        isTopRefl = true;
        if (IsCurve(params.atiType)) {
            double sss = dEndTop.dot(params.top(isegTop).t) / params.top(isegTop).len;
            topnInt.x() = (1 - sss) * params.top(isegTop).noden.x() + +sss * params.top(isegTop + 1).noden.x();
            topnInt.y() = (1 - sss) * params.top(isegTop).noden.y() + sss * params.top(isegTop + 1).noden.y();
            toptInt.x() = (1 - sss) * params.top(isegTop).nodet.x() + sss * params.top(isegTop + 1).nodet.x();
            toptInt.y() = (1 - sss) * params.top(isegTop).nodet.y() + sss * params.top(isegTop + 1).nodet.y();
        } else {
            toptInt = params.top(isegTop).t;
            topnInt = params.top(isegTop).n;
        }

        Reflect2D(
            params, newPoint, newNewPoint, true, toptInt, topnInt, params.top(isegTop).kappa, iSegz, iSegr,
            boundaryState.topCp, boundaryState.topCs, boundaryState.topRho
        );
        newNewPoint.numTopBnc = newPoint.numTopBnc + 1;
        newNewPoint.numBotBnc = newPoint.numBotBnc;
        Distances2D(
            newNewPoint.x, params.top(isegTop).x, params.bot(isegBot).x, params.top(isegTop).n, params.bot(isegBot).n,
            dEndTop, dEndBot, distEndTop, distEndBot
        );
    } else if (distBegBot > 0.0 && distEndBot <= 0.0) {
        isBotRefl = true;
        if (IsCurve(params.btyType)) {
            double sss = dEndBot.dot(params.bot(isegBot).t) / params.bot(isegBot).len;
            botnInt.x() = (1 - sss) * params.bot(isegBot).noden.x() + sss * params.bot(isegBot + 1).noden.x();
            botnInt.y() = (1 - sss) * params.bot(isegBot).noden.y() + sss * params.bot(isegBot + 1).noden.y();
            bottInt.x() = (1 - sss) * params.bot(isegBot).nodet.x() + sss * params.bot(isegBot + 1).nodet.x();
            bottInt.y() = (1 - sss) * params.bot(isegBot).nodet.y() + sss * params.bot(isegBot + 1).nodet.y();
        } else {
            botnInt = params.bot(isegBot).n;
            bottInt = params.bot(isegBot).t;
        }

        Reflect2D(
            params, newPoint, newNewPoint, false, bottInt, botnInt, params.bot(isegBot).kappa, iSegz, iSegr,
            boundaryState.bottomCp, boundaryState.bottomCs, boundaryState.bottomRho
        );
        newNewPoint.numTopBnc = newPoint.numTopBnc;
        newNewPoint.numBotBnc = newPoint.numBotBnc + 1;
        Distances2D(
            newNewPoint.x, params.top(isegTop).x, params.bot(isegBot).x, params.top(isegTop).n, params.bot(isegBot).n,
            dEndTop, dEndBot, distEndTop, distEndBot
        );
    }

    return (isBotRefl || isTopRefl);
}

bool RayTerminate(
    Ray2DPoint& point, int& nsteps, int is, double& distBegTop, double& distEndTop, double& distBegBot,
    double& distEndBot, const EngineParameters& params
)
{
    if (std::abs(point.x.x()) > params.beam->box.r || std::abs(point.x.y()) > params.beam->box.z || point.amp < 0.005 ||
        (distBegTop < 0.0 && distEndTop < 0.0) || (distBegBot < 0.0 && distEndBot < 0.0)) {
        nsteps = is + 1;
        return true;
    } else if (is >= kMaxRaySteps - 3) {
        nsteps = is;
        return true;
    }

    distBegTop = distEndTop;
    distBegBot = distEndBot;
    return false;
}

bool MainFieldMode(RayID& rinit, std::complex<float>* uAllSource, const EngineParameters& params)
{
    BoundaryState boundaryState;
    Vector2d gradc, xs;
    double distBegTop, distEndTop, distBegBot, distEndBot;
    Vector2d dEndTop, dEndBot, topnInt, botnInt, toptInt, bottInt;
    int isegTop = 0, isegBot = 0, iSegz = 0, iSegr = 0;
    Vector2d rTopSeg, rBotSeg;

    bool isTopRefl = false, isBotRefl = false;

    Ray2DPoint point0, point1, point2;
    point2.c = NAN;
    InfluenceRayInfo inflray;
    bool bounceFlag = false;

    bool isInit = RayInit(
        rinit, xs, point0, gradc, inflray.rho0, isegTop, isegBot, rTopSeg, rBotSeg, dEndTop, dEndBot, distBegTop,
        distBegBot, params, boundaryState
    );

    if (!isInit)
        return false;

    InitInfluence(
        inflray, point0, rinit, gradc, *params.pos, *params.angles, *params.beam, *params.ssp, params.freqinfo->freq,
        iSegr, iSegz
    );

    int32_t is = 0;
    int32_t nsteps = 0;

    while (true) {
        if (params.shouldStop && params.shouldStop()) {
            throw SolverCanceled{};
        }
        bool isRefl = RayUpdate(
            point0, point1, point2, isegTop, isegBot, rTopSeg, rBotSeg, dEndTop, dEndBot, distBegTop, distBegBot,
            distEndTop, distEndBot, iSegz, iSegr, isTopRefl, isBotRefl, params, boundaryState
        );

        if (!StepInfluence(
                point0, point1, inflray, is, uAllSource, params.bdry, params.ssp, params.pos, params.beam, iSegr, iSegz
            )) {
            break;
        }

        ++is;
        if (isRefl) {
            if (!StepInfluence(
                    point1, point2, inflray, is, uAllSource, params.bdry, params.ssp, params.pos, params.beam, iSegr,
                    iSegz
                ))
                break;
            point0 = point2;
            ++is;
            bounceFlag = true;
        } else {
            point0 = point1;
        }

        bool isTerminate = RayTerminate(point0, nsteps, is, distBegTop, distEndTop, distBegBot, distEndBot, params);

        if (isTerminate)
            break;
    }

    return bounceFlag;
}

int FindRoot(VectorXd& sbpTheta, double srcDeclAngle)
{
    for (Eigen::Index i = 0; i < sbpTheta.size(); i++) {
        if (srcDeclAngle < sbpTheta[i]) {
            return i - 1;
        }
    }
    return 0;
}
}  // namespace dcp::acoustic::engine
