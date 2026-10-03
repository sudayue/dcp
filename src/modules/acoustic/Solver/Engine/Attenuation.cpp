#include "Attenuation.h"

namespace dcp::acoustic::engine {

std::complex<double> ComplexSoundSpeed(double c, double alpha, double freq, const AttenuationMode& attenUnit)
{
    double omega = 2.0 * kPi * freq;
    double alphaT = 0.0;
    double f2, thorp, fg;

    if (IsNeperLoss(attenUnit)) {
        alphaT = alpha;
    } else if (IsMeterLoss(attenUnit)) {
        alphaT = alpha / 8.6858896;
    }

    else if (IsFrequencyLoss(attenUnit)) {
        alphaT = alpha * freq / 8685.8896;
    } else if (IsWavelengthLoss(attenUnit)) {
        if (c != 0.0) {
            alphaT = alpha * freq / (8.6858896 * c);
        }
    } else if (IsQualityLoss(attenUnit)) {
        if (c * alpha != 0.0) {
            alphaT = omega / (2.0 * c * alpha);
        }
    } else if (IsParameterLoss(attenUnit)) {
        if (c != 0.0) {
            alphaT = alpha * omega / c;
        }
    }

    if (IsThorpe(attenUnit)) {
        f2 = pow(freq / 1000.0, 2);
        thorp = 3.3e-3 + 0.11 * f2 / (1.0 + f2) + 44.0 * f2 / (4100.0 + f2) + 3e-4 * f2;
        thorp = thorp / 8685.8896;
        alphaT = alphaT + thorp;
    } else if (IsFrancGarr(attenUnit)) {
        fg = FrancGarr(freq / 1000);
        fg = fg / 8685.8896;
        alphaT = alphaT + fg;
    }

    alphaT = alphaT * c * c / omega;

    return std::complex<double>(c, alphaT);
    ;
}

double FrancGarr(double f)
{
    double t = 20, salinity = 35, pH = 8, zBar = 0;
    const double c = 1412 + 3.21 * t + 1.19 * salinity + 0.0167 * zBar;
    double a1, a2, a3, p1, p2, p3, f1, f2;

    a1 = 8.86 / c * pow(10, 0.78 * pH - 5);
    p1 = 1;
    f1 = 2.8 * sqrt(salinity / 35) * pow(10, 4 - 1245 / (t + 273));

    a2 = 21.44 * salinity / c * (1 + 0.025 * t);
    p2 = 1 - 1.37e-4 * zBar + 6.2e-9 * pow(zBar, 2);
    f2 = 8.17 * pow(10, 8 - 1990 / (t + 273)) / (1 + 0.0018 * (salinity - 35));

    p3 = 1 - 3.83e-5 * zBar + 4.9e-10 * pow(zBar, 2);
    if (t < 20) {
        a3 = 4.937e-4 - 2.59e-5 * t + 9.11e-7 * pow(t, 2) - 1.5e-8 * pow(t, 3);
    } else {
        a3 = 3.964e-4 - 1.146e-5 * t + 1.45e-7 * pow(t, 2) - 6.5e-10 * pow(t, 3);
    }

    double alpha = a1 * p1 * (f1 * pow(f, 2)) / (pow(f1, 2) + pow(f, 2)) +
                   a2 * p2 * (f2 * pow(f, 2)) / (pow(f2, 2) + pow(f, 2)) + a3 * p3 * pow(f, 2);

    return alpha;
}

bool IsThorpe(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kDBPerMKHzThorpe || attenUnit == AttenuationMode::kParamsLoseThorpe ||
           attenUnit == AttenuationMode::kDBPerMThorpe || attenUnit == AttenuationMode::kNepersPerMThorpe ||
           attenUnit == AttenuationMode::kQualityFactorThorpe || attenUnit == AttenuationMode::kDbPerLambdaThorpe;
}

bool IsFrancGarr(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kDBPerMKHzFrancGarr || attenUnit == AttenuationMode::kParamsLoseFrancGarr ||
           attenUnit == AttenuationMode::kDBPerMFrancGarr || attenUnit == AttenuationMode::kNepersPerMFrancGarr ||
           attenUnit == AttenuationMode::kQualityFactorFrancGarr || attenUnit == AttenuationMode::kDbPerLambdaFrancGarr;
}

bool IsFrequencyLoss(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kDBPerMKHz || attenUnit == AttenuationMode::kDBPerMKHzFrancGarr ||
           attenUnit == AttenuationMode::kDBPerMKHzThorpe;
}
bool IsParameterLoss(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kParamsLose || attenUnit == AttenuationMode::kParamsLoseFrancGarr ||
           attenUnit == AttenuationMode::kParamsLoseThorpe;
}
bool IsMeterLoss(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kDBPerM || attenUnit == AttenuationMode::kDBPerMFrancGarr ||
           attenUnit == AttenuationMode::kDBPerMThorpe;
}

bool IsNeperLoss(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kNepersPerM || attenUnit == AttenuationMode::kNepersPerMFrancGarr ||
           attenUnit == AttenuationMode::kNepersPerMThorpe;
}
bool IsQualityLoss(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kQualityFactor || attenUnit == AttenuationMode::kQualityFactorFrancGarr ||
           attenUnit == AttenuationMode::kQualityFactorThorpe;
}
bool IsWavelengthLoss(const AttenuationMode& attenUnit)
{
    return attenUnit == AttenuationMode::kDbPerWavelength || attenUnit == AttenuationMode::kDbPerLambdaFrancGarr ||
           attenUnit == AttenuationMode::kDbPerLambdaThorpe;
}
}  // namespace dcp::acoustic::engine
