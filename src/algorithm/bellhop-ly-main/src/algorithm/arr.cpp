#include "arr.h"


bool IsSecondStepOfPair( double omega, double Phase, std::complex<double> delay, Arrival *baseArr, int32_t Nt)
{
    const float phaseTol = 0.05;
    return Nt >= 1 && omega * std::abs(delay - baseArr[Nt - 1].delay) < phaseTol
    && std::abs(baseArr[Nt - 1].Phase - Phase) < phaseTol;

}




void PostProcessArrivals(const parameters &params, ArrInfo *arrinfo)
{
    const Position *Pos = params.Pos;
    for (int isz=0;isz<Pos->NSz;isz++)
    {
        int32_t maxn = 0; // LP: Maximum number of arrivals for this source
        for(int32_t iz = 0; iz < Pos->NRz_per_range; ++iz) {
            for(int32_t ir = 0; ir < Pos->NRr; ++ir) {
                size_t base = GetFieldAddr(isz,iz, ir, Pos);
                int32_t narr = arrinfo->NArr[base];
                if(narr > arrinfo->MaxNArr) {
                             
                    arrinfo->NArr[base] = narr = arrinfo->MaxNArr;
                }
                maxn = std::max(maxn, narr);
                float factor;
                bool line = (params.Beam->SourceType == Source_Mode::MODE_X_Line); // Silence MSVC warning
                if(line)
                {
                    factor = 4.0 *std::sqrt(pi);
                }
                else if (std::abs(Pos->Rr[ir] - (0.0))<1e-6)
                {
                    factor = 1e5;
                }
                else
                {
                    factor = (1.0) / std::sqrt(Pos->Rr[ir]);
                }
                for(int32_t iArr = 0; iArr < narr; ++iArr) {
                    arrinfo->Arr[base * arrinfo->MaxNArr + iArr].A *= factor;
                }

            }

        }
        arrinfo->MaxNPerSource[isz] = maxn;

    }


}







void AddArr(
    int32_t id, int32_t ir, double Amp, double omega, double Phase, std::complex<double> delay,
    const RayID &rinit, double RcvrDeclAngle, double RcvrAzimAngle, int32_t NumTopBnc,
    int32_t NumBotBnc, ArrInfo *arrinfo, const Position *Pos)
{
    size_t base      = GetFieldAddr(rinit.iSz,id, ir, Pos);
    Arrival *baseArr = &arrinfo->Arr[base * arrinfo->MaxNArr];
    int32_t &baseNArr = arrinfo->NArr[base];
    int32_t Nt;

    Nt = baseNArr;
    if(!IsSecondStepOfPair(omega, Phase, delay, baseArr, Nt))
    {
        int32_t iArr;
        if(Nt >= arrinfo->MaxNArr)
        {
            iArr = -1;
            double weakest = Amp;
            for(Nt = 0; Nt < arrinfo->MaxNArr; ++Nt) {
                if(baseArr[Nt].A < weakest) {
                    weakest = baseArr[Nt].A;
                    iArr    = Nt;
                }
            }
            if(iArr < 0) return; 
        }
        else
        {
            iArr = Nt;
            baseNArr = Nt + 1;
        }
        baseArr[iArr].A            = (float)Amp;                // amplitude
        baseArr[iArr].Phase        = (float)Phase;              // phase
        baseArr[iArr].delay        = delay;           // delay time
        baseArr[iArr].SrcDeclAngle = (float)rinit.SrcDeclAngle; // launch angle from
                                                                // source
        baseArr[iArr].SrcAzimAngle = (float)rinit.SrcAzimAngle; // launch angle from
                                                                // source
        baseArr[iArr].RcvrDeclAngle = (float)RcvrDeclAngle;     // angle ray reaches
                                                                // receiver
        baseArr[iArr].RcvrAzimAngle = (float)RcvrAzimAngle;     // angle ray reaches
                                                                // receiver
        baseArr[iArr].NTopBnc = NumTopBnc; // Number of top    bounces
        baseArr[iArr].NBotBnc = NumBotBnc; //   "       bottom
    }
    else
    {
        double AmpTot = baseArr[Nt - 1].A + (double)Amp;
        double w1     = baseArr[Nt - 1].A / AmpTot;
        double w2     = (double)Amp / AmpTot;

        baseArr[Nt - 1].delay = w1 * baseArr[Nt - 1].delay
            + w2 * (delay); // weighted sum
        baseArr[Nt - 1].A            = AmpTot;
        baseArr[Nt - 1].SrcDeclAngle = w1 * baseArr[Nt - 1].SrcDeclAngle
            + w2 * (float)rinit.SrcDeclAngle;
        baseArr[Nt - 1].SrcAzimAngle = w1 * baseArr[Nt - 1].SrcAzimAngle
            + w2 * (float)rinit.SrcAzimAngle;
        baseArr[Nt - 1].RcvrDeclAngle = w1 * baseArr[Nt - 1].RcvrDeclAngle
            + w2 * (float)RcvrDeclAngle;
        baseArr[Nt - 1].RcvrAzimAngle = w1 * baseArr[Nt - 1].RcvrAzimAngle
            + w2 * (float)RcvrAzimAngle;
    }



}
