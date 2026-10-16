#include "sspMod.h"







void EvaluateSSP(const Vector2d &x, double freq, int &iSegz, int &iSegr,SSPStructure &SSP,SSPOutput &SSPOut){
    //double cxx, cyy, cxy, cxz, cyz;
    

    switch (SSP.Type)
    {
    case SSP_Mode::MODE_N_n2Linear:
        n2Linear(x,freq, iSegz, SSP,SSPOut);
        break;
    case SSP_Mode::MODE_C_cLinear:
        cLinear(x, freq, iSegz, SSP,SSPOut);
        break;
    case SSP_Mode::MODE_P_cPCHIP:
        cPCHIP(x, freq, iSegz, SSP,SSPOut);
        break;
    case SSP_Mode::MODE_S_cCubic:
        cCubic(x, freq, iSegz, SSP,SSPOut);
        break;
    case SSP_Mode::MODE_Q_Quad :
        Quad(x,freq, iSegz, iSegr, SSP,SSPOut);
        break;
    
    case SSP_Mode::MODE_A_Analytic :
        Analytic(x,SSPOut);
        break;
    default:
        //报错
        break;
    }



}



void n2Linear(const Vector2d &x, double freq, int &iSegz,SSPStructure &SSP, SSPOutput &SSPOut)
{
    double Depth;
    double W;

    if (x.y() < SSP.z(iSegz) || x.y() > SSP.z(iSegz+1))
    {
        for (int iz = 1; iz < SSP.NPts; ++iz)
        {
            if (x.y() < SSP.z(iz))
            {
                iSegz = iz - 1;
                break;
            }
        }
    }

        //计算rho
        W = (x(1) - SSP.z(iSegz)) / (SSP.z(iSegz+1) - SSP.z(iSegz));
        SSPOut.rho = (1.0 - W) * SSP.rho(iSegz) + W * SSP.rho(iSegz + 1);


        std::complex<double> c = 1.0 / sqrt((1.0 - W) * SSP.n2(iSegz) + W * SSP.n2(iSegz + 1));
        SSPOut.c = c;
        SSPOut.gradc(0) = 0.0;
        SSPOut.gradc(1) = -0.5 * real(c) * real(c) * real(c) * std::real(SSP.n2z(iSegz));
        SSPOut.crr = 0.0;
        SSPOut.crz = 0.0;
        SSPOut.czz = 3.0 * SQ(SSPOut.gradc(1)) / real(c);

        

}
    
void cLinear(const Vector2d &x, double freq, int &iSegz, SSPStructure &SSP, SSPOutput &SSPOut)
{
    double Depth;
    double W;
    if (x(1) < SSP.z(iSegz) || x(1) > SSP.z(iSegz+1))
    {
        for (int iz = 1; iz < SSP.NPts; ++iz)
        {
            if (x(1) < SSP.z(iz))
            {
                iSegz = iz - 1;
                break;
            }
        }
    }

    //计算rho
    W = (x(1) - SSP.z(iSegz)) / (SSP.z(iSegz+1) - SSP.z(iSegz));
    SSPOut.rho = (1.0 - W) * SSP.rho(iSegz) + W * SSP.rho(iSegz + 1);

    std::complex<double> c = SSP.c(iSegz) + (x(1) - SSP.z(iSegz)) * SSP.cz(iSegz);
    SSPOut.c = c;
    SSPOut.gradc(0) = 0.0;
    SSPOut.gradc(1) = std::real(SSP.cz(iSegz));
    SSPOut.crr = 0.0;
    SSPOut.crz = 0.0;
    SSPOut.czz = 0.0;



}

void cPCHIP(const Vector2d &x, double freq, int &iSegz, SSPStructure &SSP, SSPOutput &SSPOut)
{
    double Depth;
    double xt;
    std::complex<double> c_cmplx;
    
    if (x(1) < SSP.z(iSegz) || x(1) > SSP.z(iSegz+1))
    {
        for (int iz = 1; iz < SSP.NPts; ++iz)
        {
            if (x(1) < SSP.z(iz))
            {
                iSegz = iz - 1;
                break;
            }
        }
    }

    xt = x(1) - SSP.z(iSegz);
    c_cmplx = SSP.cCoef(0, iSegz) +
                (SSP.cCoef(1, iSegz) +
                (SSP.cCoef(2, iSegz) +
                SSP.cCoef(3, iSegz) * xt) *
                    xt) *
                    xt;

    
    SSPOut.c = c_cmplx;
    SSPOut.gradc(0) = 0.0;
    SSPOut.gradc(1) = std::real(SSP.cCoef(1, iSegz) +
                                (2.0 * SSP.cCoef(2, iSegz) +
                                3.0 * SSP.cCoef(3, iSegz) * xt) *
                                xt);

    SSPOut.crr = 0.0;
    SSPOut.crz = 0.0;
    SSPOut.czz = real(2.0 * SSP.cCoef(2, iSegz) + 6.0 * SSP.cCoef(3, iSegz) * xt);

    double W = (x(1) - SSP.z(iSegz)) / (SSP.z(iSegz + 1) - SSP.z(iSegz));
    SSPOut.rho = (1.0 - W) * SSP.rho(iSegz) + W * SSP.rho(iSegz + 1); // 密度的线性插值



}

void cCubic(const Vector2d &x, double freq, int &iSegz, SSPStructure &SSP, SSPOutput &SSPOut)
{
    double hSpline;
    int iBCBeg, iBCEnd;
    std::complex<double> c_cmplx, cz_cmplx, czz_cmplx;

    if (x(1) < SSP.z(iSegz) || x(1) > SSP.z(iSegz+1))
    {
        for (int iz = 1; iz < SSP.NPts; ++iz)
        {
            if (x(1) < SSP.z(iz))
            {
                iSegz = iz - 1;
                break;
            }
        }
    }

    hSpline = x(1) - SSP.z(iSegz);
    SplineALL(SSP.cSpline, iSegz, hSpline, c_cmplx, cz_cmplx, czz_cmplx);

    SSPOut.c = c_cmplx;
    SSPOut.gradc(0) = 0.0;
    SSPOut.gradc(1) = cz_cmplx.real();
    SSPOut.crr = 0.0;
    SSPOut.crz = 0.0;
    SSPOut.czz = czz_cmplx.real();

    double W = (x(1) - SSP.z(iSegz)) / (SSP.z(iSegz + 1) - SSP.z(iSegz));
    SSPOut.rho = (1.0 - W) * SSP.rho(iSegz) + W * SSP.rho(iSegz + 1); // 密度的线性插值


}

void Quad(const Vector2d &x, double freq, int &iSegz, int &iSegr, SSPStructure &SSP, SSPOutput &SSPOut)
{   

    int AllocateStatus, iSegT, iz2;
    double c1, c2, cz1, cz2, cr, cz, s1, s2, delta_r, delta_z;
    
    if (x(1) < SSP.z(iSegz) || x(1) > SSP.z(iSegz+1))
    {
        for (int iz = 1; iz < SSP.NPts; ++iz)
        {
            if (x(1) < SSP.z(iz))
            {
                iSegz = iz - 1;
                break;
            }
        }
    }
    // 检查是否超出x方向的范围
    if (x(0) < SSP.Seg.r(0) || x(0) > SSP.Seg.r(SSP.Nr-1))
    {
        std::cout << "ray is outside the box where the ocean soundspeed is defined" << std::endl;
        std::cout << "x = (r, z) = (" << x(0) << ", " << x(1) << ")" << std::endl;
        // CALL ERROUT('sspMod: Quad', 'ray is outside the box where the soundspeed is defined');
    }

    // 检查距离分割 x(0) in (Seg_r(iSegr), Seg_r(iSegr + 1))
    if (x(0) < SSP.Seg.r(iSegr) || x(0) >= SSP.Seg.r(iSegr + 1))
    {
        for (int iSegT = 1; iSegT < SSP.Nr; ++iSegT)
        {
            if (x(0) < SSP.Seg.r(iSegT))
            {
                iSegr = iSegT - 1;
                break;
            }
        }
    }

    // for this depth, x(1), get the sound speed at both ends of the segment
        cz1 = SSP.czMat(iSegz,iSegr);
        cz2 = SSP.czMat(iSegz,iSegr + 1);

        s2 = x(1) - SSP.z(iSegz);
        delta_z = SSP.z(iSegz + 1) - SSP.z(iSegz);

        c1 = SSP.cMat(iSegz,iSegr) + s2 * cz1;
        c2 = SSP.cMat(iSegz,iSegr + 1) + s2 * cz2;

        // s1 = proportional distance of x(0) in range
        delta_r = SSP.Seg.r(iSegr + 1) - SSP.Seg.r(iSegr);
        s1 = (x(0) - SSP.Seg.r(iSegr)) / delta_r;
        s1 = std::min(s1, 1.0); // force piecewise constant extrapolation for points outside the box
        s1 = std::max(s1, 0.0); // "

        double c = (1.0 - s1) * c1 + s1 * c2;

        // interpolate the attenuation
        s2 = s2 / delta_z;
        double cimag = imag((1.0 - s2) * SSP.c(iSegz) + s2 * SSP.c(iSegz + 1)); // volume attenuation is taken from the single c(z) profile

        cz = (1.0 - s1) * cz1 + s1 * cz2;

        cr = (c2 - c1) / delta_r;

        SSPOut.c = std::complex<double>(c, cimag);
        SSPOut.gradc(0) = cr;
        SSPOut.gradc(1) = cz;
        SSPOut.crr = 0.0;
        SSPOut.crz = (cz2 - cz1) / delta_r;
        SSPOut.czz = 0.0;

        // linear interpolation for density
        double W = (x(1) - SSP.z(iSegz)) / (SSP.z(iSegz + 1) - SSP.z(iSegz));
        SSPOut.rho = (1.0 - W) * SSP.rho(iSegz) + W * SSP.rho(iSegz + 1);

}

void Analytic(const Vector2d &x, SSPOutput &SSPOut)
{


}


void AnalyticCosh(const Vector2d &x, SSPOutput &SSPOut)
{



}


