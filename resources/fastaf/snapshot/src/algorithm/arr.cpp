#include "arr.h"

#include <algorithm>

namespace {

constexpr double kArrivalPhaseTolerance = 0.5;

double wrapped_phase_delta(double a, double b)
{
    return std::remainder(a - b, 2.0 * pi);
}

bool can_merge_arrivals(double omega, const Arrival &a, const Arrival &b)
{
    return omega * std::abs(a.delay - b.delay) < kArrivalPhaseTolerance &&
           std::abs(wrapped_phase_delta(a.Phase, b.Phase)) < kArrivalPhaseTolerance;
}

void merge_arrival_pair(Arrival &dst, const Arrival &src)
{
    const double a1 = std::max(0.0, static_cast<double>(dst.A));
    const double a2 = std::max(0.0, static_cast<double>(src.A));
    const double total = a1 + a2;
    if (total <= 0.0) {
        return;
    }

    const double w1 = a1 / total;
    const double w2 = a2 / total;
    const std::complex<double> phaseVector =
        a1 * std::polar(1.0, static_cast<double>(dst.Phase)) +
        a2 * std::polar(1.0, static_cast<double>(src.Phase));

    dst.A = static_cast<float>(total);
    if (std::abs(phaseVector) > 0.0) {
        dst.Phase = static_cast<float>(std::arg(phaseVector));
    }
    dst.delay = w1 * dst.delay + w2 * src.delay;
    dst.SrcDeclAngle = static_cast<float>(
        w1 * dst.SrcDeclAngle + w2 * src.SrcDeclAngle);
    dst.SrcAzimAngle = static_cast<float>(
        w1 * dst.SrcAzimAngle + w2 * src.SrcAzimAngle);
    dst.RcvrDeclAngle = static_cast<float>(
        w1 * dst.RcvrDeclAngle + w2 * src.RcvrDeclAngle);
    dst.RcvrAzimAngle = static_cast<float>(
        w1 * dst.RcvrAzimAngle + w2 * src.RcvrAzimAngle);
}

int32_t sort_and_merge_arrivals(Arrival *arrivals, int32_t count, double omega)
{
    if (count <= 1) {
        return count;
    }

    std::sort(arrivals, arrivals + count, [](const Arrival &a, const Arrival &b) {
        if (a.delay.real() != b.delay.real()) {
            return a.delay.real() < b.delay.real();
        }
        return a.Phase < b.Phase;
    });

    int32_t mergedCount = 0;
    for (int32_t i = 0; i < count; ++i) {
        int32_t match = -1;
        for (int32_t j = mergedCount - 1; j >= 0; --j) {
            if (omega * std::abs(arrivals[i].delay.real() - arrivals[j].delay.real()) >=
                kArrivalPhaseTolerance) {
                break;
            }
            if (can_merge_arrivals(omega, arrivals[j], arrivals[i])) {
                match = j;
                break;
            }
        }

        if (match >= 0) {
            merge_arrival_pair(arrivals[match], arrivals[i]);
        } else {
            if (mergedCount != i) {
                arrivals[mergedCount] = arrivals[i];
            }
            ++mergedCount;
        }
    }
    return mergedCount;
}

} // namespace

bool IsSecondStepOfPair( double omega, double Phase, std::complex<double> delay, Arrival *baseArr, int32_t Nt)
{
    if (Nt < 1) {
        return false;
    }
    Arrival candidate{};
    candidate.Phase = static_cast<float>(Phase);
    candidate.delay = delay;
    return can_merge_arrivals(omega, baseArr[Nt - 1], candidate);

}




void PostProcessArrivals(const parameters &params, ArrInfo *arrinfo)
{
    const Position *Pos = params.Pos;
    const double omega = 2.0 * pi * params.freqinfo->freq;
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
                Arrival *baseArr = &arrinfo->Arr[base * arrinfo->MaxNArr];
                narr = sort_and_merge_arrivals(baseArr, narr, omega);
                arrinfo->NArr[base] = narr;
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
                    baseArr[iArr].A *= factor;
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
