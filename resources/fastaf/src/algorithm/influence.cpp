#include "influence.h"

#include <algorithm>

bool Init_Influence(InfluenceRayInfo&inflray,const Ray2DPoint &point0,RayID &rinit,
    const Vector2d &gradc,const Position&pos,const AnglesStructure&angles,const BeamStructure&beam,
    SSPStructure &ssp,double freq,
    int &iSegr,int&iSegz)//初始化Influence起点
{
    bool isGaussian = is_GaussianGeomInfl(beam);

    inflray.init = rinit;
    inflray.freq0 = freq;
    inflray.omega = 2.0 * pi * freq;
    inflray.c0 = point0.c;
    inflray.xs = point0.x;

    inflray.RadMax = (50.0)*point0.c/freq;
    inflray.Dalpha = angles.Dalpha;

    const double BeamWindow = 4.0;
    inflray.BeamWindow = isGaussian ? BeamWindow : 1.0;
    inflray.iBeamWindow2 = beam.iBeamWindow * beam.iBeamWindow;
    inflray.Ratio1 = std::sqrt(std::abs(std::cos(rinit.alpha)));
    if(beam.SourceType == Source_Mode::MODE_X_Line) {inflray.Ratio1 = 1.0;}//线声源
    if(isGaussian){inflray.Ratio1 /= GaussScaleFactor();} //高斯缩放
    if(is_CervenyInfl(beam))
    {
        inflray.epsilon1 = PickEpsilon(inflray.omega,point0.c,gradc,
                     rinit.alpha,angles.Dalpha,beam);
    }

    inflray.rcp_q0 = inflray.Dalpha/ point0.c;
    inflray.phase = 0.0;

    if(is_SGBInfl(beam))
    {
        inflray.qOld = 1.0;
    }
    else
    {
        inflray.qOld = QScalar(point0.q);
    }

    if(is_RayCenInfl(beam))
    {
        if(is_CervenyInfl(beam))
        {
            inflray.rayn1 = Vector2d(0.0,1.0);
            inflray.rayn2 = Vector2d(NAN,NAN);
            inflray.x = Vector2d(0.0,0.0);
            inflray.lastValid = false;
        }
        else{
            inflray.rayn1 = Vector2d(point0.t.y(), -point0.t.x())*point0.c;
            inflray.rayn2 = Vector2d(NAN,NAN);
            inflray.x = point0.x;
            inflray.lastValid = std::abs(inflray.rayn1.y()) >= 1e-6;
        }
        }
        else{
            inflray.x = point0.x;
        }

    inflray.kmah = 1;

    if(is_SGBInfl(beam))
    {
        inflray.ir = 0;
    }
    else if (is_GeometricInfl(beam)&&is_CartesianInfl(beam))
    {
        double r = point0.x.x();
        inflray.ir = BinarySearchGT(pos.Rr, r);
        if(point0.t.x()< 0.0 && inflray.ir>0)  --inflray.ir;
    }

    if (is_CervenyInfl(beam)&&is_CartesianInfl(beam))
    {
        std:complex<double> eps0,pB0,qB0;
        Compute_eps_pB_qB(eps0,pB0,qB0,point0,inflray,beam);
        inflray.gamma = Compute_gamma(point0,pB0,qB0,ssp,freq,iSegr,iSegz);
    }
    else{ inflray.gamma = 0.0; }

    return true;

}

////////////////////////////////////////////////////////////////////////////////
// Cerveny step functions
////////////////////////////////////////////////////////////////////////////////
bool Step_InfluenceCervenyRayCen(const Ray2DPoint &point0,const Ray2DPoint &point1,
    InfluenceRayInfo &inflray,int is,std::complex<float> *uAllSources,
    const BdryType *Bdry,const Position&pos,const BeamStructure&Beam)
{
    std::complex<double> eps0, eps1, pB0, pB1, qB0, qB1, gamma0, gamma1;

    Compute_eps_pB_qB(eps0, pB0, qB0, point0, inflray, Beam);
    Compute_eps_pB_qB(eps1, pB1, qB1, point1, inflray, Beam);
    gamma0 = pB0 / qB0;
    gamma1 = pB1 / qB1;

    Vector2d rayn1, dummy;
    rayn1 = Vector2d(point1.t.y(), -point1.t.x())*point1.c;
    dummy = Vector2d(NAN, NAN); 
    if(std::abs(rayn1.y()) < DBL_EPSILON) return true;

    if(IsDuplicatePoint(point0, point1, false))
    {
        inflray.lastValid = true;
        inflray.x = point1.x;
        inflray.rayn1 = rayn1;
        return true;
    }

    int old_kmah = inflray.kmah;
    BranchCut(qB0,qB1,Beam.BeamType.getBeamWidthType(),inflray.kmah);

    //该step遍历所有的接收器
    for(int iz = 0;iz<pos.NRz_per_range;iz++)
    {
        double zR = pos.Rz[iz];
        for(int image = 1;image<=Beam.Nimage;++image)
        {
            double nA, rA, nB, rB;
            int32_t ir1, ir2; 
            Compute_N_R_IR(
                nB, rB, ir2, FlipBeamForImage(point1.x, image, Bdry),
                FlipNormalForImage(rayn1, image), zR, pos);
            Compute_N_R_IR(
                nA, rA, ir1, FlipBeamForImage(inflray.x, image, Bdry),
                FlipNormalForImage(inflray.rayn1, image), zR, pos);

            if(inflray.lastValid && ir1 <ir2)
            {
                for(int ir = ir1+1;ir<=ir2;++ir)
                {
                    double w, n, nSq, c;
                    std::complex<double> q, gamma, tau, contri;
                    w     = (pos.Rr[ir] - rA) / (rB - rA);
                    q     = qB0 + w * (qB1 - qB0);
                    gamma = gamma0 + w * (gamma1 - gamma0);
                    n     = nA + w * (nB - nA);
                    nSq   = SQ(n);

                    if (gamma.imag() > 0.0) continue;
                    if(-0.5 * inflray.omega * gamma.imag() * nSq
                       < inflray.iBeamWindow2) 
                    { // Within beam window?
                        c      = point0.c;
                        tau    = point0.tau + w * (point1.tau - point0.tau);
                        contri = inflray.Ratio1 * point1.Amp
                            * std::sqrt(c * std::abs(eps1) / q)
                            * std::exp(
                                     -std::complex<double>(0.0, 1.0)
                                     * (inflray.omega * (tau + 0.5 * gamma * nSq)
                                        - point1.Phase));

                        std::complex<double> P_n = -std::complex<double>(0.0, 1.0) * inflray.omega * gamma * n * contri;
                        std::complex<double> P_s = -std::complex<double>(0.0, 1.0) * inflray.omega / c * contri;
                        int32_t kmah = old_kmah;
                        BranchCut(qB0, q,Beam.BeamType.getBeamWidthType(),kmah); // Get correct branch of
                        if(kmah < 0) contri = -contri;
                        if(image == 2) contri = -contri;
                        if(!is_MODE_Coherent(Beam))
                        {
                            contri = contri *std::conj(contri);
                        }
                        contri *= Hermite(n, inflray.RadMax, 2.0 * inflray.RadMax);
                        AddToField(uAllSources, cpxd2cpxf(contri),ir, iz, inflray, &pos);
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


bool Step_InfluenceCervenyCart(const Ray2DPoint &point0,const Ray2DPoint &point1,
    InfluenceRayInfo &inflray,std::complex<float> *uAllSources,
    const BdryType *Bdry,SSPStructure &ssp,
    int &iSegr,int& iSegz, double freq,
    const Position&pos,const BeamStructure&beam)
{
    std::complex<double> eps0, eps1, pB0, pB1, qB0, qB1, gamma0, gamma1;
    double zR;
    // need to add logic related to NRz_per_range

    // During reflection imag(q) is constant and adjacent normals cannot bracket
    // a segment of the TL line, so no special treatment is necessary
    Compute_eps_pB_qB(eps0, pB0, qB0, point0, inflray, beam);
    Compute_eps_pB_qB(eps1, pB1, qB1, point1, inflray, beam);

    // Form gamma and KMAH index
    // Treatment of KMAH index is incorrect for 'Cerveny' style beam width BeamType
    gamma0        = inflray.gamma;
    gamma1        = Compute_gamma(point1, pB1, qB1,ssp, freq,iSegr, iSegz);
    inflray.gamma = gamma1;


    int32_t old_kmah = inflray.kmah;
    BranchCut(qB0, qB1, beam.BeamType.getBeamWidthType(),inflray.kmah );
    const double rA = point0.x.x();
    const double rB = point1.x.x();
    const bool continueRay = rB <= pos.Rr[pos.NRr - 1];
    if (IsDuplicatePoint(point0, point1, false)) return continueRay;
    // 贡献区间为 (rA, rB]，跨过末接收点的步长也须先累加。
    const int irA = LastReceiverAtOrBefore(rA, pos);
    const int irB = LastReceiverAtOrBefore(rB, pos);

    for(int32_t ir = irA + 1; ir <= irB; ++ir) 
    {
        double w, c;
        Vector2d x, rayt;
        std::complex<double>  q, tau, gamma, cnst;
        w     = (pos.Rr[ir] - rA) / (rB - rA);
        x     = point0.x + w * (point1.x - point0.x);
        rayt  = point0.t + w * (point1.t - point0.t);
        c     = point0.c + w * (point1.c - point0.c);
        q     = qB0 + w * (qB1 - qB0);
        tau   = point0.tau + w * (point1.tau - point0.tau);
        gamma = gamma0 + w * (gamma1 - gamma0);

        if (gamma.imag() > 0.0) continue;

        cnst = inflray.Ratio1 * std::sqrt(c * std::abs(eps0) / q);

        // Get correct branch of STD::sqrt
        int32_t kmah = old_kmah;
        BranchCut(qB0, q, beam.BeamType.getBeamWidthType(),kmah );
        if(kmah < 0) cnst = -cnst;

        for(int32_t iz = 0; iz < pos.NRz_per_range; ++iz)
        {
            zR = pos.Rz[iz];

            std::complex<double>  contri = 0.0;
            for(int32_t image = 1; image <= beam.Nimage; ++image) 
            {
                double deltaz, Polarity;
                if(image == 1) { // True beam
                    deltaz   = zR - x.y();
                    Polarity = 1.0;
                } else if(image == 2) { // Surface reflected beam
                    deltaz   = -zR + 2.0 * Bdry->Top.HS.Depth - x.y();
                    Polarity = -1.0;
                } else if(image == 3) { // Bottom  reflected beam
                    deltaz   = -zR + 2.0 * Bdry->Bot.HS.Depth - x.y();
                    Polarity = 1.0; // assumes rigid bottom
                } else {
                    //报错
                    deltaz = Polarity = NAN;
                }

                if(inflray.omega * gamma.imag() * SQ(deltaz) < inflray.iBeamWindow2)
                {
                    contri += Polarity * point1.Amp
                        * Hermite(deltaz, inflray.RadMax, 2.0 * inflray.RadMax)
                        * std::exp(
                                  -std::complex<double>(0.0, 1.0)
                                  * (inflray.omega
                                         * (tau + rayt.y() * deltaz + gamma * SQ(deltaz))
                                     - point1.Phase));
                }
            }
                if(is_MODE_Coherent(beam))
                {
                    contri = cnst * contri;
                }
                else
                {
                   // contri = contri * std::conj(contri);
                   double intensity = std::norm(contri*cnst);
                   contri = std::complex<double>(intensity,0.0);
                }
                AddToField(uAllSources, cpxd2cpxf(contri),ir, iz,inflray, &pos);
        }

    }
    return continueRay;
}



////////////////////////////////////////////////////////////////////////////////
// Geom step functions
////////////////////////////////////////////////////////////////////////////////
bool InfluenceGeoCore(double s,double n1,double n2,const Vector2d &dq,const std::complex<double> &dtau,
    int ir,int iz,int is,const Ray2DPoint &point0,const Ray2DPoint &point1,
    double RcvrDeclAngle,double RcvrAzimAngle,
    const InfluenceRayInfo &inflray,std::complex<float> *uAllSources,std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const Position&pos,const BeamStructure&beam,EigenInfo &eigen,ArrInfo &arrInfo,bool is_Veclocity)
{   

    bool isGaussian = is_GaussianGeomInfl(beam);
    Vector2d qInterp = point0.q + s*dq;
    double qFinal = QScalar(qInterp);

    double n1prime, sigma;
    [[maybe_unused]] double n2prime, sigma_orig; // sigma = beam radius
    double beamCoordDist;

    sigma = sigma_orig = std::abs(qFinal * inflray.rcp_q0);
    AdjustSigma(sigma, point0, point1, inflray, beam);
    beamCoordDist = n1prime = n1;

    if(beamCoordDist >= inflray.BeamWindow*sigma
        && !(is_RayCenInfl(beam) && isGaussian))
    {   
        // receiver is outside the beam
        return false;
    }
    std::complex<double> delay = point0.tau + s * dtau; // interpolated delay
    double cfactor = point1.c;
    cfactor = std::sqrt(cfactor);

    double cnst = inflray.Ratio1 * cfactor * point1.Amp / std::sqrt(std::abs(qFinal));
    double w;
    if(isGaussian)
    {
        w = std::exp(-0.5 * SQ(n1prime / sigma)) * (sigma_orig / sigma);
    }
    else
    {
        w = (sigma - n1prime) / sigma; // hat function: 1 on center, 0 on edge
    }

    double phaseInt = FinalPhase((isGaussian? point1:point0),inflray,qFinal);
    ApplyContribution(
        uAllSources, vAllSources,hAllSources,
        s,cnst, w, inflray.omega, delay, phaseInt, RcvrDeclAngle,
        RcvrAzimAngle, ir, iz, is, inflray, point0,point1, pos, beam, eigen, arrInfo,is_Veclocity);



    return true;
}


bool Step_InfluenceGeoRayCen(
    const Ray2DPoint &point0, const Ray2DPoint &point1, InfluenceRayInfo &inflray,
    int32_t is, std::complex<float> *uAllSources, std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const Position *Pos, const BeamStructure &Beam,EigenInfo &eigen, ArrInfo &arrinfo,bool is_Veclocity)
{
    double phaseq = QScalar(point0.q);
    IncPhaseIfCaustic(inflray, phaseq, true);
    inflray.qOld = phaseq;

    Vector2d dq = point1.q - point0.q;
    std::complex<double> dtau     = point1.tau - point0.tau;

    Vector2d rayn1 = Vector2d(point1.t.y(), -point1.t.x()) * point1.c;
    Vector2d rayn2 = Vector2d(NAN, NAN);

    if(std::abs(rayn1.y()<1e-10));

    if(IsDuplicatePoint(point0, point1, is_HatGeomInfl(Beam)))
    {
        inflray.lastValid = true;
        inflray.x         = point1.x;
        inflray.rayn1     = rayn1;
        inflray.rayn2     = rayn2;
        return true;
    }

    double RcvrDeclAngle, RcvrAzimAngle;
    ReceiverAngles(RcvrDeclAngle, RcvrAzimAngle, point1.t, inflray);
    // During reflection imag(q) is constant and adjacent normals cannot bracket
    // a segment of the TL line, so no special treatment is necessary

    for (int iz = 0;iz<Pos->NRz_per_range;iz++)
    {
        double zR = Pos->Rz[iz];

        double mA, mB;
        double nA, nB, rA, rB;
        int32_t irA, irB;
        if(!inflray.lastValid)
        {
            nA = 1e10;
            rA = 1e10;
            irA = 0;     
        }
        else{
            Compute_N_R_IR(nA, rA, irA, inflray.x, inflray.rayn1, zR, *Pos);
        }
        Compute_N_R_IR(nB, rB, irB, point1.x, rayn1, zR, *Pos);

        // 几何射线中心分支沿用首接收点作为遍历下界。
        irA = std::max(irA, 0);
        irB = std::max(irB, 0);
        if(irA == irB) continue;
        // *** Compute contributions to bracketed receivers ***
        // Was previously the below, but changed to always step from A to B
        // like BELLHOP/BELLHOP3D to match the order of eigenrays and arrivals
        // int32_t ir = bhc::min(irA, irB) + 1; ir <= bhc::max(irA, irB); ++ir

        int32_t notii = (irB <= irA) ? 0 : 1; // LP: not a typo
        for(int32_t ir = irA + notii; ir != irB + notii; ir += (notii << 1) - 1) {
            double s  = (Pos->Rr[ir] - rA) / (rB - rA); // LP: called w in 2D
            double n1 = std::abs(nA + s * (nB - nA));   // normal distance to ray
            double n2 = NAN; // LP: n1, n2 were called n, m in 3D
            InfluenceGeoCore(
                s, n1, n2, dq, dtau, ir, iz, is, point0, point1,
                RcvrDeclAngle, RcvrAzimAngle, inflray, uAllSources, vAllSources, hAllSources,
                *Pos, Beam, eigen,arrinfo,is_Veclocity);
        }



    }
    inflray.lastValid = true;
    inflray.x         = point1.x;
    inflray.rayn1     = rayn1;
    inflray.rayn2     = rayn2;
    return true;

}

/**
 * Geometric, hat-shaped or Gaussian beams in Cartesian coordintes
 *
 * uAllSources: complex pressure field
 */

 bool Step_InfluenceGeoCart(
    const Ray2DPoint &point0, const Ray2DPoint &point1, InfluenceRayInfo &inflray,
    int32_t is, std::complex<float> *uAllSources, std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const Position *Pos, const BeamStructure *Beam,EigenInfo *eigen, ArrInfo *arrinfo,bool is_Veclocity)
{
    double rA = inflray.x.x();
    double rB = point1.x.x();
    Vector2d x_ray = point0.x;
    Vector2d rayt = point1.x - point0.x;
    double rlen = rayt.norm();
    if(isSmallValue(rlen,point1.x.x(),false)) 
    {   
        //std::cout<<"skip the point"<<std::endl;
        return true;
    }

    rayt /= rlen;
    //printf("is rA rB %d %20.17f %20.17f\n", is, rA, rB);

    Vector2d rayn1 = Vector2d(-rayt.y(), rayt.x());

    double RcvrDeclAngle, RcvrAzimAngle;
    ReceiverAngles(RcvrDeclAngle, RcvrAzimAngle, rayt, inflray);

    Vector2d dq = point1.q - point0.q;
    std::complex<double> dtau = point1.tau - point0.tau;
    double phaseq = QScalar(point0.q);
    IncPhaseIfCaustic(inflray, phaseq, true);
    inflray.qOld = phaseq;

    double zmin,zmax;
    double sigma,RadiusMax;
    sigma = std::max(std::abs(point0.q.x()),std::abs(point1.q.x()))*inflray.rcp_q0
            / std::abs(rayt.x());
    AdjustSigma(sigma, point0, point1, inflray, *Beam);
    RadiusMax = inflray.BeamWindow *sigma;

    if(std::abs(rayt.x())>float(0.50001))   // shallow angle ray 窄角射线
    {
        zmin = std::min(point0.x.y(), point1.x.y()) - RadiusMax;
        zmax = std::max(point0.x.y(), point1.x.y()) + RadiusMax;
    }
    else{
        zmin = -DBL_MAX;
        zmax = DBL_MAX;
    } // steep angle ray 宽角射线

    // compute beam influence for this segment of the ray
    while (true)
    {   
        // std::cout<<"rA = "<<rA<<", rB = "<<rB<<", ir = "<<inflray.ir<<std::endl;
        //std::cout<<"Pos->Rr[inflray.ir] = "<<Pos->Rr[inflray.ir]<<std::endl;
        if(Pos->Rr[inflray.ir] >= std::min(rA, rB)
           && Pos->Rr[inflray.ir] < std::max(rA, rB))
        {
            Vector2d x_rcvr;
            x_rcvr.x() = Pos->Rr[inflray.ir];
            for(int iz = 0; iz < Pos->NRz_per_range; ++iz) {
                int tempiz = iz;
                if(Beam->GridType == Grid_Mode::MODE_I_Irregular) tempiz = inflray.ir;

                x_rcvr.y() = Pos->Rz[tempiz];
                if(x_rcvr.y() < zmin || x_rcvr.y() > zmax) continue;

                Vector2d x_rcvr_ray = x_rcvr - x_ray;

                // linear interpolation of q's.
                // proportional distance along ray
                double s = x_rcvr_ray.dot(rayt) / rlen;
                // std::cout<<"is = "<<is <<"  s:"<<s<<std::endl;
                // std::cout<<"x_rcvr_ray:"<<x_rcvr_ray.x()<<","<<x_rcvr_ray.y()<<std::endl;
                // std::cout<<"rayt:"<<rayt.x()<<","<<rayt.y()<<std::endl;

                // normal distance to ray
                double n1 = std::abs(x_rcvr_ray.dot(rayn1));
                double n2 = NAN;

                InfluenceGeoCore(
                    s, n1, n2, dq, dtau, inflray.ir, iz, is, point0, point1,
                    RcvrDeclAngle, RcvrAzimAngle, inflray, uAllSources, vAllSources, hAllSources,
                    *Pos,*Beam,*eigen, *arrinfo,is_Veclocity);
            }
        }
         // receiver not bracketed; bump receiver index, inflray.ir, towards rB
        int32_t irTT;
        if(rB > Pos->Rr[inflray.ir]) {
            if(inflray.ir >= Pos->NRr - 1) break; // go to next step on ray
            irTT = inflray.ir + 1;                // bump right
            if(Pos->Rr[irTT] >= rB) break;        // go to next step on ray
        } else {
            if(inflray.ir <= 0) break;     // go to next step on ray
            irTT = inflray.ir - 1;         // bump left
            if(Pos->Rr[irTT] <= rB) break; // go to next step on ray
        }
        inflray.ir = irTT;
    }

    inflray.x = point1.x;
    return true;


}

/**
 * Bucker's Simple Gaussian Beams in Cartesian coordinates
 */
bool Step_InfluenceSGB(
    const Ray2DPoint &point0, const Ray2DPoint &point1,
    InfluenceRayInfo &inflray, int32_t is, std::complex<float> *uAllSources, std::complex<float> *vAllSources, std::complex<float> *hAllSources, 
    const Position *Pos,const BeamStructure *Beam, EigenInfo *eigen, ArrInfo *arrinfo,bool is_Veclocity)
{
    double w;
    Vector2d x, rayt;
    std::complex<double> tau;
    double RcvrDeclAngle, RcvrAzimAngle;
    ReceiverAngles(RcvrDeclAngle, RcvrAzimAngle, point1.t, inflray);
    const double beta = 0.98; // Beam Factor
    double a          = -4.0 * std::log(beta) / SQ(inflray.Dalpha);
    double cn         = inflray.Dalpha * std::sqrt(a / pi);
    double rA         = point0.x.x();

    double rB = point1.x.x();

    double q = point0.q.x();
    IncPhaseIfCaustic(inflray, q, false);
    inflray.qOld = q;

    // Loop over bracketed receiver ranges
    while(std::abs(rB - rA) > 1.0e3 * spacing(rA) && rB > Pos->Rr[inflray.ir]) {
        w    = (Pos->Rr[inflray.ir] - rA) / (rB - rA);
        x    = point0.x + w * (point1.x - point0.x);
        rayt = point0.t + w * (point1.t - point0.t);
        q    = point0.q.x() + w * (point1.q.x()- point0.q.x());
        tau  = point0.tau + w * (point1.tau - point0.tau);

        double sint = ((double)(is + 1) + w) * Beam->deltas;

        IncPhaseIfCaustic(inflray, q, false);

        // printf("is ir %d %d\n", is, inflray.ir);

        for(int iz = 0; iz < Pos->NRz_per_range; ++iz) {
            double deltaz = Pos->Rz[iz] - x.y(); // ray to rcvr distance

            double Adeltaz = std::abs(deltaz);
            if(Adeltaz < inflray.RadMax || is_MODE_Coherent(*Beam)) {

                double cpa = std::abs(deltaz * (rB - rA))
                    / std::sqrt(SQ(rB - rA) + SQ(point1.x.y() - point0.x.y()));
                double ds       = std::sqrt(SQ(deltaz) - SQ(cpa));
                double sx1      = sint + ds;
                double thet     = std::atan(cpa / sx1);
                std::complex<double> delay     = tau + rayt.y() * deltaz;
                double cnst     = inflray.Ratio1 * cn * point1.Amp / std::sqrt(sx1);
                w             = std::exp(-a * SQ(thet));
                double phaseInt = point1.Phase + inflray.phase;
                ApplyContribution(
                    uAllSources, vAllSources, hAllSources,sx1,
                    cnst, w, inflray.omega, delay, phaseInt, RcvrDeclAngle,
                    RcvrAzimAngle, inflray.ir, iz, is, inflray, point0,point1, *Pos, *Beam,
                    *eigen, *arrinfo,is_Veclocity);
            }
        }

        inflray.qOld = q;
        ++inflray.ir;
        if(inflray.ir >= Pos->NRr) return false;
    }

    return true;

}
////////////////////////////////////////////////////////////////////////////////
// Main step function
////////////////////////////////////////////////////////////////////////////////
bool Step_Influence(
    const Ray2DPoint &point0, const Ray2DPoint &point1, InfluenceRayInfo &inflray,
    int32_t is, std::complex<float>*uAllSources,std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const BdryType *Bdry,SSPStructure *ssp, const Position *Pos, const BeamStructure *Beam,
    int &iSegr,int &iSegz,double &freq,
    EigenInfo *eigen, ArrInfo *arrinfo,bool is_Veclocity)
{
    if(point1.q(0) > 1e15){
        return false;
    } 
    if (is_CervenyInfl(*Beam))
    {
        if (is_RayCenInfl(*Beam))
        {
            return Step_InfluenceCervenyRayCen(point0, point1, inflray, is, uAllSources, Bdry, *Pos, *Beam);
        }
        else
        {
            return Step_InfluenceCervenyCart(point0, point1, inflray, uAllSources,
                Bdry,*ssp, iSegr, iSegz,freq,*Pos, *Beam);
        }
    }
    else if(is_SGBInfl(*Beam))
    {
        return Step_InfluenceSGB(point0, point1, inflray, is, uAllSources,vAllSources,hAllSources, Pos, Beam, eigen, arrinfo,is_Veclocity);
    }        
    else if(is_GeometricInfl(*Beam))
    {   
        if(is_CartesianInfl(*Beam))
        {
            return Step_InfluenceGeoCart(point0, point1, inflray, is, uAllSources, vAllSources,hAllSources,Pos, Beam, eigen, arrinfo,is_Veclocity);
        }
        else
        {
            return Step_InfluenceGeoRayCen(point0, point1, inflray, is, uAllSources, vAllSources,hAllSources,Pos, *Beam, *eigen, *arrinfo,is_Veclocity);
        } 
    }
    else{
        //报错
        return false;
    }
}


void ScalePressure(double Dalpha,double c,std::complex<double>epsilon1,
    std::complex<double>epsilon2,VectorXd r,std::complex<float> *uAllSources,
    int NRz,int Nr,double freq,const BeamStructure *Beam)
{
    double cnst;
    // Compute scale factor for field
    if(is_CervenyInfl(*Beam))
    {
        cnst =  -Dalpha *std::sqrt(freq)/c ;
    }
    else { cnst = -1.0;}
    // For incoherent run, convert intensity to pressure
    if(!is_MODE_Incoherent(*Beam))
    {
        for(int32_t irz = 0; irz < NRz; ++irz) {
            for(int32_t ir = 0; ir < Nr; ++ir) {
                size_t addr = (NRz + irz) * Nr + ir;
                uAllSources[addr]     = std::complex<double>(std::sqrt(uAllSources[addr].real()), 0.0f);
            }
        }
    }
    for (int ir = 0; ir < Nr; ++ir)
    {
        double factor;
        if(Beam->SourceType == Source_Mode::MODE_X_Line)
        {
            const float local_pi = 3.14159265f;
                factor               = -4.0 * std::sqrt(local_pi) * cnst;
        }
        else
        {
            if(std::abs(r[ir]-0.0f) < 1e-6)
            {
                factor = 0.0;
            }
            else
            {
                factor = cnst / (double)std::sqrt(std::abs(r[ir]));
            }
        }

        for(int32_t irz = 0; irz < NRz; ++irz) {
            size_t addr = (NRz + irz) * Nr + ir;
            uAllSources[addr] *= (float)factor;
        }

    }









}




void ApplyContribution(std::complex<float>*uAllSources,std::complex<float>*vAllSources,std::complex<float>*hAllSources,
    double s,double cnst,double w,double omega,std::complex<double> delay,double phaseInt,double RcvrDeclAngle, double RcvrAzimAngle,
    int ir,int iz,int is,const InfluenceRayInfo &inflray,const Ray2DPoint &point0,const Ray2DPoint &point1,
    const Position&pos,const BeamStructure&beam,EigenInfo &eigen,ArrInfo &arrInfo,bool is_Veclocity)
{
    if (is_MODE_EigenRay(beam)) //本征声线
    {
        RecordEigenHit(ir, iz, is, inflray.init, &eigen);
    }
    else if(is_MODE_Arrivals(beam)) //到达结构
    {
        AddArr(iz,ir,cnst*w,omega,phaseInt,delay,inflray.init,RcvrDeclAngle,RcvrAzimAngle,point1.NumTopBnc,
            point1.NumBotBnc,&arrInfo,&pos);
    }
    else{
        //算振速
        if(is_Veclocity)
        {
            //  // 计算差值和比率
            // const double dqds = (point1.q.x() - point0.q.x());
            // const double q = point0.q.x() + s*dqds;
            // const double cs = point0.c;
            // const double dcds = point1.c - point0.c;
            // const double rs = point0.x.x();

            // // 计算射线方向单位向量及其导数
            // Vector2d rayt = point1.x - point0.x;
            // const double rlen = rayt.norm();
            // rayt /= rlen; // 将rayt归一化
            // const double drds = rayt.x();

            // // 复杂计算部分
            // std::complex<double> V_contri;
            // if(is_MODE_Coherent(beam))
            // {
            //     V_contri = w*(-cnst / (1i * omega * inflray.rho_0 * cs)) *
            //             (-1i * omega + 1.0 / 2.0 * (dcds - cs * (drds / rs + dqds / q))) *
            //             std::exp(1i * (omega * delay - phaseInt))*(inflray.rho_0*inflray.c0); // 相干振速
            // }
            // else
            // {   
            //     //
            //     V_contri = w*SQ(std::abs((-cnst / (1i * omega * inflray.rho_0 * cs)) *
            //     (-1i * omega + 1.0 / 2.0 * (dcds - cs * (drds / rs + dqds / q))) *
            //     std::exp(1i * (omega * delay - phaseInt))*(inflray.rho_0*inflray.c0))); // 非相干振速
            // }

            // AddToField(hAllSources, cpxd2cpxf(V_contri*cos(RcvrDeclAngle/RadDeg)), ir, iz, inflray, &pos);//水平振速
            // AddToField(vAllSources, cpxd2cpxf(V_contri*sin(RcvrDeclAngle/RadDeg)), ir, iz, inflray, &pos);//垂直振速
        }



        //算声压
        std::complex<float> dfield;
        if(is_MODE_Coherent(beam))
        {
            // std::complex<double> ess = omega * delay - phaseInt;
            // std::complex<double> eesx =  std::exp(-1i * (omega * delay - phaseInt));
            // double eesss = cnst * w;
            // std::complex<double> dfieldd = eesss * eesx;
            dfield = cpxd2cpxf(cnst * w * std::exp(-1i * (omega * delay - phaseInt)));
        }
        else
        {
            double v = cnst * std::exp((omega * delay).imag());
            v = SQ(v) *w;
            if(is_GaussianGeomInfl(beam))
            {
                v *=GaussScaleFactor();
            }
            dfield = std::complex<float>((float)v, 0.0f);
        }
        AddToField(uAllSources, dfield, ir, iz, inflray, &pos);

    }


}















void RecordEigenHit(int ir,int iz,int is, const RayID &rinit,EigenInfo *eigenInfo)//记录本次击中点的特征信息
{
    int mi = __atomic_fetch_add(&eigenInfo->neigen, 1,__ATOMIC_RELAXED);
    eigenInfo->hits[mi].ir = ir;
    eigenInfo->hits[mi].iz = iz;
    eigenInfo->hits[mi].is = is;
    eigenInfo->hits[mi].ialpha = rinit.iAlpha;
    eigenInfo->hits[mi].isz = rinit.iSz;

}

void AddToField(
    std::complex<float>*uAllSources, const std::complex<float> &dfield, int32_t ir, int32_t iz,
    const InfluenceRayInfo &inflray, const Position *Pos)
{
    size_t base = GetFieldAddr(inflray.init.iSz,iz,ir,Pos);
    AtomicAddCpx(uAllSources + base, dfield);
    // std::complex<float> *u = uAllSources + base;
    // *u += dfield;
}


//格式化单个声源的声压
void ScalePressure(double Dalpha,double c,VectorXd &r,std::complex<float> *uSingleSource,
    int NRz,int Nr,double freq,const BeamStructure *Beam)
{
    double cnst;

    if(is_CervenyInfl(*Beam))
    {
        cnst = -Dalpha *std::sqrt(freq)/c ;
    }
    else { cnst = -1.0;}

    if(!is_MODE_Coherent(*Beam))
    {
        for(int irz = 0;irz<NRz;irz++)
        {
            for(int ir = 0;ir<Nr;ir++)
            {
                size_t addr =  irz * Nr + ir;
                uSingleSource[addr] = std::complex<double> (std::sqrt(uSingleSource[addr].real()), 0.0f);
            }
        }
    }

    for(int32_t ir = 0; ir < Nr; ++ir) {
        double factor;
        if(Beam->SourceType == Source_Mode::MODE_X_Line) {
            const float local_pi = 3.14159265f;
            factor               = (-4.0) * std::sqrt(local_pi) * cnst;
        } else {
            if(r[ir] == 0.0f) {
                factor = (0.0); // avoid /0 at origin, return pressure = 0
            } else {
                factor = cnst / (double)std::sqrt(std::abs(r[ir]));
            }
        }

        for(int32_t irz = 0; irz < NRz; ++irz) {
            size_t addr = irz * Nr + ir;
            uSingleSource[addr] *= (double)factor;
        }

    }






}












bool IsDuplicatePoint(const Ray2DPoint &point0, const Ray2DPoint &point1, bool const_thresh)
{
    return isSmallValue(std::abs(point1.x.x() - point0.x.x()), point1.x.x(), const_thresh);
}

int LastReceiverAtOrBefore(double range, const Position& position)
{
    const auto* begin = position.Rr.data();
    const auto* end = begin + position.NRr;
    auto next = std::upper_bound(begin, end, range);
    // 沿用等距轴近整数索引的舍入容差，以实际相邻接收点间距换算为米。
    if (next != begin && next != end && *next - range < 1.0e-6 * (*next - next[-1])) {
        ++next;
    }
    return static_cast<int>(next - begin) - 1;
}

void AdjustSigma(double &sigma,const Ray2DPoint&point0, const Ray2DPoint &point1,const InfluenceRayInfo &inflray,const BeamStructure &beam)//调整sigma
{
    if(!is_GaussianGeomInfl(beam))return;

    double lambda = point0.c / inflray.freq0;
    sigma = std::max(sigma,
                std::min(float(0.2) * inflray.freq0 * point1.tau.real(),pi*lambda));

}

double GaussScaleFactor()//计算高斯尺度因子
{
    return std::sqrt(2.0 * pi);
}


double QScalar(const Vector2d &q)
{
    return q.x();
}
double QScalar(const MatrixXd &q)
{
    return q.determinant(); //行列式
}

void Compute_N_R_IR(double &n,double &r,int &ir,const Vector2d &x,const Vector2d&normal,double zR,
    const Position &Pos) //计算N_R_IR三个量
{
    n = (zR - x.y())/normal.y();
    r = x.x() + n * normal.x();
    ir = LastReceiverAtOrBefore(r, Pos);
}

std::complex<double>PickEpsilon(double omega,double c,const Vector2d &gradc,double angle,double Dangle,
    const BeamStructure &beam)
{
    std::complex<double> epsilonOpt;
    double halfwidth =0;
    double cz ;
    switch(beam.BeamType.getBeamType())
    {
        case Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian:
        case Beam_Mode::Beam_Type::MODE_R_Cerveny_rayCentered:
            switch(beam.BeamType.getBeamWidthType())
            {
                case Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling:
                    halfwidth = 2.0 /((omega/c)*Dangle);
                    epsilonOpt = std::complex<double>(0.0,0.5*omega*halfwidth*halfwidth);
                    break;
                case Beam_Mode::Beam_Width_Type::MODE_M_Minimum_Width:
                    halfwidth = std::sqrt(2.0*c*1000.0*beam.rLoop/omega);
                    epsilonOpt = std::complex<double>(0.0,0.5*omega*halfwidth*halfwidth);
                    break;
                case Beam_Mode::Beam_Width_Type::MODE_W_WKB:
                    halfwidth = std::numeric_limits<double>::max();
                    cz = gradc.y();
                    epsilonOpt = (cz == float(0.0) )? 
                                 1.0e10 : (-std::sin(angle) / std::cos(angle * angle)) * c * c / cz;
                    break;
            }
        break;

        case Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian:
        case Beam_Mode::Beam_Type::MODE_g_Geometric_rayCentered:
            halfwidth = 2.0/((omega/c)*Dangle);
            epsilonOpt = std::complex<double>(0.0,0.5*omega*halfwidth*halfwidth);
            break;

        case Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian:
            halfwidth = 2.0/((omega/c)*Dangle);
            epsilonOpt = std::complex<double>(0.0,0.5*omega*halfwidth*halfwidth);
            break;

        case Beam_Mode::Beam_Type::MODE_S_Gaussian_Simple:
            halfwidth = 2.0/((omega/c)*Dangle);
            epsilonOpt = std::complex<double>(0.0,0.5*omega*halfwidth*halfwidth);
            break;
    }
    return epsilonOpt*beam.epsMultiplier;
}

std::complex<double>Compute_gamma(const Ray2DPoint &point,const std::complex<double>&pB,
    const std::complex<double> &qB,SSPStructure &SSP, double freq,
    int &iSegr,int&iSegz)
{
    Vector2d rayt = point.c * point.t;
    Vector2d rayn = Vector2d(rayt.y(), -rayt.x());
    SSPOutput sspout;
    EvaluateSSP(point.x,freq,iSegz,iSegr,SSP,sspout);

    double csq = sspout.c.real() * sspout.c.real();
    double cS = sspout.gradc.dot(rayt);
    double cN = sspout.gradc.dot(rayn);

    double Tr = rayt.x();
    double Tz = rayt.y();

    if(qB != double(0.0)) {
        return 0.5* (pB / qB * SQ(Tr) + float(2.0) * cN / csq * Tz * Tr - cS / csq * SQ(Tz));
    } else {
        return 0.0;
    }


}
void Compute_eps_pB_qB(std::complex<double> &eps,std::complex<double> &pB,std::complex<double> &qB,const Ray2DPoint &point,
    const InfluenceRayInfo &inflray,const BeamStructure &beam)
{
    if(beam.BeamType.getBeamWidthType()== Beam_Mode::Beam_Width_Type::MODE_C_Cerveny)
    {
        eps = std::complex<double>(0.0,1.0) * std::abs(point.q.x()/point.q.y());
    }
    else
    {
        eps = inflray.epsilon1;
    }
    pB = point.p.x() + eps * point.p.y();
    qB = point.q.x() + eps * point.q.y();

}

Vector2d FlipBeamForImage(const Vector2d &x,int image,const BdryType *Bdry)
{
    if (image == 1)
    {return x;}
    else if (image == 2)
    {
        return Vector2d(x.x(), 2.0*Bdry->Top.HS.Depth-x.y());
    }
    else if (image == 3)
    {
        return Vector2d(x.x(), 2.0*Bdry->Bot.HS.Depth-x.y());
    }
    else
    {
        //报错
        return Vector2d(NAN, NAN);
    }
}

Vector2d FlipNormalForImage(const Vector2d &rayn, int32_t image)
{
    return Vector2d(rayn.x(), rayn.y() * ((image == 2) ? double(-1.0) : double(1.0)));
}


double FinalPhase(const Ray2DPoint &point,const InfluenceRayInfo &inflray,double q)
{
    double phaseInt = point.Phase + inflray.phase;
    if(IsAtCaustic(inflray, q, true))
    {
        phaseInt = inflray.phase + pi/2.0;
    } 
    return phaseInt;
}
bool IsAtCaustic(const InfluenceRayInfo &inflray, double q, bool qleq0)
{
    if(qleq0) {
        return (q <= 0.0 && inflray.qOld > 0.0)
            || (q >= 0.0 && inflray.qOld < 0.0);
    } else {
        return (q < 0.0 && inflray.qOld >= 0.0)
            || (q > 0.0 && inflray.qOld <= 0.0);
    }
}

void IncPhaseIfCaustic(InfluenceRayInfo &inflray, double q, bool qleq0)
{
    if(IsAtCaustic(inflray, q, qleq0)) inflray.phase += pi / 2.0;
}

void ReceiverAngles(double &RcvrDeclAngle, double &RcvrAzimAngle, const Vector2d &rayt,
    const InfluenceRayInfo&inflray)
{
    double angleXY = RadDeg *std::atan2(rayt.y(), rayt.x());
    RcvrDeclAngle = angleXY;
    RcvrAzimAngle = inflray.init.SrcAzimAngle;
}



















double Hermite(double x, double x1, double x2)
    {
        double Ax, u;

        Ax = std::abs(x);

        if (Ax <= x1)
        {
            return 1.0;
        }
        else if (Ax >= x2)
        {
            return 0.0;
        }
        else
        {
            u = (Ax - x1) / (x2 - x1);
            return (1.0 + 2.0 * u) * std::pow((1.0 - u), 2);
        }
    }


void BranchCut(std::complex<double> q1C, std::complex<double> q2C, Beam_Mode::Beam_Width_Type Beam_Width_Type, int &KMAH)
{
        double q1 = std::real(q1C);
        double q2 = std::real(q2C);

        if (Beam_Width_Type ==Beam_Mode::Beam_Width_Type::MODE_W_WKB)
        {
            if ((q1 < 0.0 && q2 >= 0.0) || (q1 > 0.0 && q2 <= 0.0))
            {
                KMAH = -KMAH;
            }
        }
        else
        {
            if (std::real(q2C) < 0.0)
            {
                double q1 = std::imag(q1C);
                double q2 = std::imag(q2C);
                if ((q1 < 0.0 && q2 >= 0.0) || (q1 > 0.0 && q2 <= 0.0))
                {
                    KMAH = -KMAH;
                }
            }
        }
}
