#include "Interpolation.h"

namespace dcp::acoustic::engine {

void Linspace(double a, double b, int n, Eigen::VectorXd& x)
{
    if (n < 1) {
        throw std::runtime_error("Interpolation 数值计算出现无效状态");
        return;
    }

    x.resize(n);
    if (n == 1) {
        x[0] = a;
        return;
    }

    double h = (b - a) / (n - 1);
    for (int i = 0; i < n - 1; ++i) {
        x[i] = a + i * h;
    }
    x[n - 1] = b;
}

void SubTab(VectorXd& x, int nx)
{
    double deltax;

    if (nx >= 3) {
        if (x[2] == -999.9) {
            if (x[1] == -999.9) {
                x[1] = x[0];
            }
            deltax = (x[1] - x[0]) / (nx - 1);
            for (int i = 0; i < nx; ++i) {
                x[i] = x[0] + i * deltax;
            }
        }
    }
}

void Sort(VectorXd& x, int n)
{
    if (n == 1)
        return;

    double xTemp;
    int iRight, iLeft, iMiddle;

    for (int i = 1; i < n; ++i) {
        xTemp = x[i];

        if (xTemp < x[0]) {
            for (int j = i; j > 0; --j) {
                x[j] = x[j - 1];
            }
            x[0] = xTemp;
        } else if (xTemp < x[i - 1]) {
            iRight = i - 1;
            iLeft = 0;

            while (iRight > iLeft + 1) {
                iMiddle = (iLeft + iRight) / 2;
                if (xTemp < x[iMiddle]) {
                    iRight = iMiddle;
                } else {
                    iLeft = iMiddle;
                }
            }

            for (int j = i; j > iRight + 1; --j) {
                x[j] = x[j - 1];
            }
            x[iRight] = xTemp;
        }
    }
}

int GetNumJobs(const Position* pos, const AnglesStructure* angles)
{
    int ret = 1;
    ret *= angles->nalpha;
    ret *= pos->nSz;
    return ret;
}

bool GetJobIndex(RayID& rinit, int job, const Position* pos, const AnglesStructure* angles)
{
    rinit.iAlpha = job % angles->nalpha;
    job /= angles->nalpha;
    rinit.iSz = job;

    return (rinit.iSz < pos->nSz);
}

size_t GetFieldAddr(int32_t isz, int32_t id, int32_t ir, const Position* pos)
{
    return ((size_t)isz * (size_t)pos->nRzPerRange + (size_t)id) * (size_t)pos->nRr + (size_t)ir;
}

double Spacing(double const& x)
{
    return std::abs(std::nextafter(x, 0.0) - x);
}

bool IsSmallValue(double delta, double ref, bool constThresh)
{
    const double threadshold = constThresh ? float(1.0e-4) : double(1.0e3) * Spacing(ref);
    return delta < threadshold;
}

int32_t BinarySearchGT(const Eigen::VectorXd& vec, double target)
{
    int32_t low = -1;
    int32_t hi = vec.size() - 1;

    while (low < hi) {
        int32_t t = (low + hi + 1) / 2;

        if (vec(t) <= target) {
            low = t;
        } else if (t <= 0) {
            return 0;
        } else if (vec(t - 1) <= target) {
            return t;
        } else {
            hi = t - 1;
        }
    }

    return hi;
}

bool IsRay(const BeamStructure& beam)
{
    return (beam.runType == RunMode::kRay);
}
bool IsEigenRay(const BeamStructure& beam)
{
    return (beam.runType == RunMode::kEigenRay || beam.runType == RunMode::kEigenRayArrivals);
}
bool IsArrivals(const BeamStructure& beam)
{
    return (beam.runType == RunMode::kArrivals || beam.runType == RunMode::kEigenRayArrivals);
}
bool IsIncoherent(const BeamStructure& beam)
{
    return (beam.runType == RunMode::kIncoherent);
}
bool IsCoherent(const BeamStructure& beam)
{
    return (beam.runType == RunMode::kCoherent);
}
bool IsSemiCoherent(const BeamStructure& beam)
{
    return (beam.runType == RunMode::kSemiCoherent);
}

bool IsCervenyInfl(const BeamStructure& beam)
{
    auto beamKind = beam.beamType.GetBeamType();
    return (
        (beamKind == BeamOptions::BeamKind::kCervenyRayCentered) ||
        (beamKind == BeamOptions::BeamKind::kCervenyCartesian)
    );
}
bool IsGeometricInfl(const BeamStructure& beam)
{
    auto beamKind = beam.beamType.GetBeamType();

    return (
        (beamKind == BeamOptions::BeamKind::kGeometricCartesian) ||
        (beamKind == BeamOptions::BeamKind::kGeometricRayCentered) ||
        (beamKind == BeamOptions::BeamKind::kGaussianCartesian) ||
        (beamKind == BeamOptions::BeamKind::kGaussianRayCentered)
    );
}

bool IsSGBInfl(const BeamStructure& beam)
{
    return ((beam.beamType.GetBeamType() == BeamOptions::BeamKind::kGaussianSimple));
}
bool IsCartesianInfl(const BeamStructure& beam)
{
    auto beamKind = beam.beamType.GetBeamType();
    return (
        (beamKind == BeamOptions::BeamKind::kGeometricCartesian) ||
        (beamKind == BeamOptions::BeamKind::kGaussianCartesian) ||
        (beamKind == BeamOptions::BeamKind::kCervenyCartesian)
    );
}

bool IsRayCenInfl(const BeamStructure& beam)
{
    auto beamKind = beam.beamType.GetBeamType();
    return (
        (beamKind == BeamOptions::BeamKind::kGeometricRayCentered) ||
        (beamKind == BeamOptions::BeamKind::kGaussianRayCentered) ||
        (beamKind == BeamOptions::BeamKind::kCervenyRayCentered)
    );
}
bool IsHatGeomInfl(const BeamStructure& beam)
{
    auto beamKind = beam.beamType.GetBeamType();
    return (
        (beamKind == BeamOptions::BeamKind::kGeometricCartesian) ||
        (beamKind == BeamOptions::BeamKind::kGeometricRayCentered)
    );
}

bool IsGaussianGeomInfl(const BeamStructure& beam)
{
    auto beamKind = beam.beamType.GetBeamType();
    return (
        (beamKind == BeamOptions::BeamKind::kGaussianCartesian) ||
        (beamKind == BeamOptions::BeamKind::kGaussianRayCentered)
    );
}

std::complex<float> ComplexDoubleToFloat(const std::complex<double>& a)
{
    return std::complex<float>(float(a.real()), float(a.imag()));
}

std::complex<double> ComplexFloatToDouble(const std::complex<float>& a)
{
    return std::complex<double>(double(a.real()), double(a.imag()));
}
}  // namespace dcp::acoustic::engine
