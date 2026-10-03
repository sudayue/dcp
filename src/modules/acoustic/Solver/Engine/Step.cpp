#include "Step.h"

namespace dcp::acoustic::engine {

void Step2D(Ray2DPoint& ray0, Ray2DPoint& ray2, Vector2d topx, Vector2d topn, Vector2d botx, Vector2d botn,
            const EngineParameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSegz, int& iSegr)
{
    int iSegz0, iSegr0, iSmallStepCtr = 0;

    Vector2d urayt0, urayt1, ray2n, gradcjump;

    double csq0, cnn0Csq0, csq1, cnn1Csq1, h, halfh, hw0, hw1, cnjump, csjump, w0, w1, rm, rn;

    SSPOutput sspOut0, sspOut1, sspOut2;

    Ray2DPoint ray1;

    EvaluateSSP(ray0.x, iSegz, iSegr, *params.ssp, sspOut0);

    csq0 = sspOut0.c.real() * sspOut0.c.real();
    cnn0Csq0 = sspOut0.crr * std::pow(ray0.t(1), 2) - 2.0 * sspOut0.crz * ray0.t(0) * ray0.t(1) +
               sspOut0.czz * std::pow(ray0.t(0), 2);
    iSegz0 = iSegz;
    iSegr0 = iSegr;

    h = params.beam->deltas;
    urayt0(0) = sspOut0.c.real() * ray0.t(0);
    urayt0(1) = sspOut0.c.real() * ray0.t(1);

    ReduceStep2D(ray0.x, urayt0, iSegz0, iSegr0, topx, topn, botx, botn, h, params, rTopSeg, rBotSeg, iSmallStepCtr);
    halfh = 0.5 * h;

    ray1.x(0) = ray0.x(0) + halfh * urayt0(0);
    ray1.x(1) = ray0.x(1) + halfh * urayt0(1);
    ray1.t(0) = ray0.t(0) - halfh * sspOut0.gradc(0) / csq0;
    ray1.t(1) = ray0.t(1) - halfh * sspOut0.gradc(1) / csq0;
    ray1.p(0) = ray0.p(0) - halfh * cnn0Csq0 * ray0.q(0);
    ray1.p(1) = ray0.p(1) - halfh * cnn0Csq0 * ray0.q(1);
    ray1.q(0) = ray0.q(0) + halfh * sspOut0.c.real() * ray0.p(0);
    ray1.q(1) = ray0.q(1) + halfh * sspOut0.c.real() * ray0.p(1);

    EvaluateSSP(ray1.x, iSegz, iSegr, *params.ssp, sspOut1);
    csq1 = sspOut1.c.real() * sspOut1.c.real();
    cnn1Csq1 = sspOut1.crr * std::pow(ray1.t(1), 2) - 2.0 * sspOut1.crz * ray1.t(0) * ray1.t(1) +
               sspOut1.czz * std::pow(ray1.t(0), 2);

    urayt1(0) = sspOut1.c.real() * ray1.t(0);
    urayt1(1) = sspOut1.c.real() * ray1.t(1);

    ReduceStep2D(ray0.x, urayt1, iSegz0, iSegr0, topx, topn, botx, botn, h, params, rTopSeg, rBotSeg, iSmallStepCtr);

    w1 = h / (2.0 * halfh);
    w0 = 1.0 - w1;
    hw0 = h * w0;
    hw1 = h * w1;

    ray2.x(0) = ray0.x(0) + hw0 * urayt0(0) + hw1 * urayt1(0);
    ray2.x(1) = ray0.x(1) + hw0 * urayt0(1) + hw1 * urayt1(1);
    ray2.t(0) = ray0.t(0) - hw0 * sspOut0.gradc(0) / csq0 - hw1 * sspOut1.gradc(0) / csq1;
    ray2.t(1) = ray0.t(1) - hw0 * sspOut0.gradc(1) / csq0 - hw1 * sspOut1.gradc(1) / csq1;
    ray2.p(0) = ray0.p(0) - hw0 * cnn0Csq0 * ray0.q(0) - hw1 * cnn1Csq1 * ray1.q(0);
    ray2.p(1) = ray0.p(1) - hw0 * cnn0Csq0 * ray0.q(1) - hw1 * cnn1Csq1 * ray1.q(1);
    ray2.q(0) = ray0.q(0) + hw0 * sspOut0.c.real() * ray0.p(0) + hw1 * sspOut1.c.real() * ray1.p(0);
    ray2.q(1) = ray0.q(1) + hw0 * sspOut0.c.real() * ray0.p(1) + hw1 * sspOut1.c.real() * ray1.p(1);
    ray2.tau = ray0.tau + hw0 / std::complex<double>(sspOut0.c.real(), sspOut0.c.imag()) + hw1 / sspOut1.c;

    ray2.amp = ray0.amp;
    ray2.phase = ray0.phase;
    ray2.numTopBnc = ray0.numTopBnc;
    ray2.numBotBnc = ray0.numBotBnc;

    EvaluateSSP(ray2.x, iSegz, iSegr, *params.ssp, sspOut2);
    ray2.c = sspOut2.c.real();

    if (iSegz != iSegz0 || iSegr != iSegr0) {
        gradcjump(0) = sspOut2.gradc(0) - sspOut0.gradc(0);
        gradcjump(1) = sspOut2.gradc(1) - sspOut0.gradc(1);

        ray2n(0) = -ray2.t(1);
        ray2n(1) = ray2.t(0);

        cnjump = gradcjump(0) * ray2n(0) + gradcjump(1) * ray2n(1);
        csjump = gradcjump(0) * ray2.t(0) + gradcjump(1) * ray2.t(1);

        if (iSegz != iSegz0) {
            rm = ray2.t(0) / ray2.t(1);
        } else {
            rm = -ray2.t(1) / ray2.t(0);
        }

        rn = rm * (2 * cnjump - rm * csjump) / sspOut2.c.real();
        ray2.p(0) = ray2.p(0) - ray2.q(0) * rn;
        ray2.p(1) = ray2.p(1) - ray2.q(1) * rn;
    }
}

void ReduceStep2D(Vector2d x0, Vector2d urayt, int iSegz0, int iSegr0, Vector2d topx, Vector2d topn, Vector2d botx,
                  Vector2d botn, double& h, const EngineParameters& params, Vector2d rTopSeg, Vector2d rBotSeg,
                  int& iSmallStepCtr)
{
    double hInt, hTop, hBot, hSeg, hBoxr, hBoxz;
    Vector2d x, d, d0, rSeg;

    x = x0 + h * urayt;

    hInt = std::numeric_limits<double>::max();
    if (std::abs(urayt.y()) > std::numeric_limits<double>::epsilon()) {
        if (params.ssp->z(iSegz0) > x.y()) {
            hInt = (params.ssp->z(iSegz0) - x0.y()) / urayt.y();
        } else if (params.ssp->z(iSegz0 + 1) < x.y()) {
            hInt = (params.ssp->z(iSegz0 + 1) - x0.y()) / urayt.y();
        }
    }

    hTop = std::numeric_limits<double>::max();
    d = x - topx;

    if (topn.dot(d) > std::numeric_limits<double>::epsilon()) {
        d0 = x0 - topx;
        hTop = -d0.dot(topn) / urayt.dot(topn);
    }

    hBot = std::numeric_limits<double>::max();
    d = x - botx;

    if (botn.dot(d) > std::numeric_limits<double>::epsilon()) {
        d0 = x0 - botx;
        hBot = -d0.dot(botn) / (urayt.dot(botn));
    }

    rSeg(0) = std::max(rTopSeg(0), rBotSeg(0));
    rSeg(1) = std::min(rTopSeg(1), rBotSeg(1));

    if (params.ssp->type == SspMode::kQuad) {
        rSeg(0) = std::max(rSeg(0), params.ssp->seg.r(iSegr0));
        rSeg(1) = std::min(rSeg(1), params.ssp->seg.r(iSegr0 + 1));
    }

    hSeg = std::numeric_limits<double>::max();
    if (std::abs(urayt.x()) > std::numeric_limits<double>::epsilon()) {
        if (x.x() < rSeg(0)) {
            hSeg = -(x0.x() - rSeg(0)) / urayt.x();
        } else if (x.x() > rSeg(1)) {
            hSeg = -(x0.x() - rSeg(1)) / urayt.x();
        }
    }

    hBoxr = std::numeric_limits<double>::max();
    hBoxz = std::numeric_limits<double>::max();

    if (std::abs(x(0)) > params.beam->box.r) {
        hBoxr = (params.beam->box.r - std::abs(x0.x())) / std::abs(urayt.x());
    }
    if (std::abs(x(1)) > params.beam->box.z) {
        hBoxz = (params.beam->box.z - std::abs(x0.y())) / std::abs(urayt.y());
    }

    h = std::min(std::min(std::min(std::min(std::min(std::min(h, hInt), hTop), hBot), hSeg), hBoxr), hBoxz);
    if (h < 1.0e-4 * params.beam->deltas) {
        h = 1.0e-4 * params.beam->deltas;
        iSmallStepCtr++;
    } else {
        iSmallStepCtr = 0;
    }
}
}  // namespace dcp::acoustic::engine
