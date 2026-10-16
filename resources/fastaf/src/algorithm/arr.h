#ifndef ARR_H
#define ARR_H

#include "bhc_params.h"
#include "util.h"

bool IsSecondStepOfPair( double omega, double Phase, std::complex<double> delay, Arrival *baseArr, int32_t Nt);

void PostProcessArrivals(const parameters &params, ArrInfo *arrinfo);
void AddArr(
    int32_t id, int32_t ir, double Amp, double omega, double Phase, std::complex<double> delay,
    const RayID &rinit, double RcvrDeclAngle, double RcvrAzimAngle, int32_t NumTopBnc,
    int32_t NumBotBnc, ArrInfo *arrinfo, const Position *Pos);



#endif //ARR_H