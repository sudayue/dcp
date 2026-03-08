#include "step.h"





void Step2D(Ray2DPoint& ray0, Ray2DPoint& ray2,
    Vector2d Topx, Vector2d Topn, Vector2d Botx, Vector2d Botn, const parameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSegz, int& iSegr)
{
    int iSegz0, iSegr0, iSmallStepCtr = 0;
    // Vector2d gradc0, gradc1, gradc2, urayt0, urayt1, ray2n, gradcjump;
    Vector2d urayt0, urayt1, ray2n, gradcjump;
    // double c0, cimag0, crr0, crz0, czz0, csq0, cnn0_csq0,
    //     c1, cimag1, crr1, crz1, czz1, csq1, cnn1_csq1,
    //     c2, cimag2, crr2, crz2, czz2, h, halfh, hw0, hw1, rho,
    //     cnjump, csjump, w0, w1, RM, RN;
    double csq0, cnn0_csq0,
            csq1, cnn1_csq1,
            h, halfh, hw0, hw1,
            cnjump, csjump, w0, w1, RM, RN;

    SSPOutput sspOut0,sspOut1, sspOut2;
    
    Ray2DPoint ray1;

    // Phase 1 (an Euler step)
    EvaluateSSP(ray0.x,params.freqinfo->freq, iSegz, iSegr, *params.SSP, sspOut0);


    csq0 = sspOut0.c.real() * sspOut0.c.real();
    cnn0_csq0 = sspOut0.crr * std::pow(ray0.t(1), 2) - 2.0 * sspOut0.crz * ray0.t(0) * ray0.t(1) + sspOut0.czz * std::pow(ray0.t(0), 2);
    iSegz0 = iSegz; // make note of current layer
    iSegr0 = iSegr;

    h = params.Beam->deltas;     // initially set the step h, to the basic one, deltas
    urayt0(0) = sspOut0.c.real() * ray0.t(0); // unit tangent
    urayt0(1) = sspOut0.c.real() * ray0.t(1);

    //std::cout<<"ray0.t "<<ray0.t.transpose()<<std::endl;

    ReduceStep2D(ray0.x, urayt0, iSegz0, iSegr0, Topx, Topn, Botx, Botn, h, params, rTopSeg, rBotSeg, iSmallStepCtr); // reduce h to land on boundary
    halfh = 0.5 * h;                                                                                                  // first step of the modified polygon method is a half step
    
    ray1.x(0) = ray0.x(0) + halfh * urayt0(0);
    ray1.x(1) = ray0.x(1) + halfh * urayt0(1);
    ray1.t(0) = ray0.t(0) - halfh * sspOut0.gradc(0) / csq0;
    ray1.t(1) = ray0.t(1) - halfh * sspOut0.gradc(1) / csq0;
    ray1.p(0) = ray0.p(0) - halfh * cnn0_csq0 * ray0.q(0);
    ray1.p(1) = ray0.p(1) - halfh * cnn0_csq0 * ray0.q(1);
    ray1.q(0) = ray0.q(0) + halfh * sspOut0.c.real() * ray0.p(0);
    ray1.q(1) = ray0.q(1) + halfh * sspOut0.c.real() * ray0.p(1);



    // Phase 2
    EvaluateSSP(ray1.x,params.freqinfo->freq, iSegz, iSegr, *params.SSP,sspOut1);
    csq1 = sspOut1.c.real() * sspOut1.c.real();
    cnn1_csq1 = sspOut1.crr * std::pow(ray1.t(1), 2) - 2.0 * sspOut1.crz * ray1.t(0) * ray1.t(1) + sspOut1.czz * std::pow(ray1.t(0), 2);

    urayt1(0) = sspOut1.c.real() * ray1.t(0); // unit tangent
    urayt1(1) = sspOut1.c.real() * ray1.t(1);

    ReduceStep2D(ray0.x, urayt1, iSegz0, iSegr0, Topx, Topn, Botx, Botn, h, params, rTopSeg, rBotSeg, iSmallStepCtr); // reduce h to land on boundary

    // use blend of f' based on proportion of a full step used.
    w1 = h / (2.0 * halfh);
    w0 = 1.0 - w1;
    hw0 = h * w0;
    hw1 = h * w1;

    ray2.x(0) = ray0.x(0) + hw0 * urayt0(0) + hw1 * urayt1(0);
    ray2.x(1) = ray0.x(1) + hw0 * urayt0(1) + hw1 * urayt1(1);
    ray2.t(0) = ray0.t(0) - hw0 * sspOut0.gradc(0) / csq0 - hw1 * sspOut1.gradc(0) / csq1;
    ray2.t(1) = ray0.t(1) - hw0 * sspOut0.gradc(1) / csq0 - hw1 * sspOut1.gradc(1) / csq1;
    ray2.p(0) = ray0.p(0) - hw0 * cnn0_csq0 * ray0.q(0) - hw1 * cnn1_csq1 * ray1.q(0);
    ray2.p(1) = ray0.p(1) - hw0 * cnn0_csq0 * ray0.q(1) - hw1 * cnn1_csq1 * ray1.q(1);
    ray2.q(0) = ray0.q(0) + hw0 * sspOut0.c.real() * ray0.p(0) + hw1 * sspOut1.c.real() * ray1.p(0);
    ray2.q(1) = ray0.q(1) + hw0 * sspOut0.c.real() * ray0.p(1) + hw1 * sspOut1.c.real() * ray1.p(1);
    ray2.tau = ray0.tau + hw0 / std::complex<double>(sspOut0.c.real(), sspOut0.c.imag()) + hw1 / sspOut1.c;

    ray2.Amp = ray0.Amp;
    ray2.Phase = ray0.Phase;
    ray2.NumTopBnc = ray0.NumTopBnc;
    ray2.NumBotBnc = ray0.NumBotBnc;

    // If we crossed an interface, apply jump condition
    EvaluateSSP(ray2.x, params.freqinfo->freq, iSegz, iSegr,*params.SSP, sspOut2);
    ray2.c = sspOut2.c.real();


    if (iSegz != iSegz0 || iSegr != iSegr0)
    {
        gradcjump(0) = sspOut2.gradc(0) - sspOut0.gradc(0);
        gradcjump(1) = sspOut2.gradc(1) - sspOut0.gradc(1);

        ray2n(0) = -ray2.t(1); // ray normal
        ray2n(1) = ray2.t(0);

        cnjump = gradcjump(0) * ray2n(0) + gradcjump(1) * ray2n(1);
        csjump = gradcjump(0) * ray2.t(0) + gradcjump(1) * ray2.t(1);

        if (iSegz != iSegz0)
        {                               // crossing in depth
            RM = ray2.t(0) / ray2.t(1); // this is tan(alpha) where alpha is the angle of incidence
        }
        else
        {                                // crossing in range
            RM = -ray2.t(1) / ray2.t(0); // this is tan(alpha) where alpha is the angle of incidence
        }

        RN = RM * (2 * cnjump - RM * csjump) / sspOut2.c.real();
        ray2.p(0) = ray2.p(0) - ray2.q(0) * RN;
        ray2.p(1) = ray2.p(1) - ray2.q(1) * RN;
    }
    // std::cout<<"ray2.x "<<ray2.x.transpose()<<std::endl;
    // std::cout<<"ray2.t "<<ray2.t.transpose()<<std::endl;
    // std::cout<<"ray2.p "<<ray2.p.transpose()<<std::endl;
    // std::cout<<"ray2.q "<<ray2.q.transpose()<<std::endl;
    // std::cout<<"ray2.tau "<<ray2.tau<<std::endl;
    // std::cout<<"ray2.Amp "<<ray2.Amp<<std::endl;
}



void ReduceStep2D(Vector2d x0, Vector2d urayt, int iSegz0, int iSegr0, Vector2d Topx, Vector2d Topn, Vector2d Botx, Vector2d Botn, double& h,
    const parameters& params, Vector2d rTopSeg, Vector2d rBotSeg, int& iSmallStepCtr)
{
    double hInt, hTop, hBot, hSeg, hBoxr, hBoxz;
    Vector2d x, d, d0, rSeg;

    x = x0 + h * urayt;

    // interface crossing in depth
    hInt = std::numeric_limits<double>::max();
    if (std::abs(urayt.y()) > std::numeric_limits<double>::epsilon())
    {   
        
        if (params.SSP->z(iSegz0) > x.y())
        {
            hInt = (params.SSP->z(iSegz0) - x0.y()) / urayt.y();
        }
        else if (params.SSP->z(iSegz0 + 1) < x.y())
        {
            hInt = (params.SSP->z(iSegz0 + 1) - x0.y()) / urayt.y();
        }
    }

    // top crossing
    hTop = std::numeric_limits<double>::max();
    d = x - Topx;

    if (Topn.dot(d) > std::numeric_limits<double>::epsilon())
    {
        d0 = x0 - Topx;
        hTop = -d0.dot(Topn) / urayt.dot(Topn);
    }

    // bottom crossing
    hBot = std::numeric_limits<double>::max();
    d = x - Botx;

    if (Botn.dot(d) > std::numeric_limits<double>::epsilon())
    {
        d0 = x0 - Botx;
        hBot = -d0.dot(Botn) / (urayt.dot(Botn));
    }

    // top or bottom segment crossing in range
    rSeg(0) = std::max(rTopSeg(0), rBotSeg(0));
    rSeg(1) = std::min(rTopSeg(1), rBotSeg(1));

    if (params.SSP->Type == SSP_Mode::MODE_Q_Quad)
    {
        rSeg(0) = std::max(rSeg(0), params.SSP->Seg.r(iSegr0));
        rSeg(1) = std::min(rSeg(1), params.SSP->Seg.r(iSegr0 + 1));
    }

    hSeg = std::numeric_limits<double>::max();
    if (std::abs(urayt.x()) > std::numeric_limits<double>::epsilon())
    {
        if (x.x() < rSeg(0))
        {
            hSeg = -(x0.x() - rSeg(0)) / urayt.x();
        }
        else if (x.x() > rSeg(1))
        {
            hSeg = -(x0.x() - rSeg(1)) / urayt.x();
        }
    }

    // ray mask using a box centered at (0, 0)
    hBoxr = std::numeric_limits<double>::max();
    hBoxz = std::numeric_limits<double>::max();

    if (std::abs(x(0)) > params.Beam->Box.r)
    {
        hBoxr = (params.Beam->Box.r - std::abs(x0.x())) / std::abs(urayt.x());
    }
    if (std::abs(x(1)) > params.Beam->Box.z)
    {
        hBoxz = (params.Beam->Box.z - std::abs(x0.y())) / std::abs(urayt.y());
    }

    h = std::min(std::min(std::min(std::min(std::min(std::min(h, hInt), hTop), hBot), hSeg), hBoxr), hBoxz);
    if (h < 1.0e-4 * params.Beam->deltas)
    {
        h = 1.0e-4 * params.Beam->deltas;
        iSmallStepCtr++;
    }
    else
    {
        iSmallStepCtr = 0;
    }

}