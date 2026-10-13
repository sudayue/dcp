#ifndef DCP_ACOUSTIC_ENGINE_PARAMETERS_H
#define DCP_ACOUSTIC_ENGINE_PARAMETERS_H

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include <Eigen/Dense>

namespace dcp::acoustic::engine {
using namespace Eigen;
using namespace std;
constexpr double kPi = 3.14159265358979323846;
constexpr bool kThreeD = false;
constexpr double kRadDeg = 180 / kPi;
constexpr double kDegRad = kPi / 180;
constexpr double kInfiniteRange = 1.0e8;
constexpr int kMaxRaySteps = 50000;
constexpr double kPhaseTolerance = 0.05;
constexpr int kMaxSoundSpeedPoints = 1001;
constexpr std::complex<float> kImaginaryUnit(0, 1);
template <class TValue>
auto Square(const TValue& value)
{
    return value * value;
}
enum class SspMode
{
    kN2Linear,
    kLinear,
    kPchip,
    kCubic,
    kAnalytic,
    kQuad,
};
enum class AttenuationMode
{
    kDBPerMKHz,
    kParamsLose,
    kDBPerM,
    kNepersPerM,
    kQualityFactor,
    kDbPerWavelength,

    kDBPerMKHzThorpe,
    kParamsLoseThorpe,
    kDBPerMThorpe,
    kNepersPerMThorpe,
    kQualityFactorThorpe,
    kDbPerLambdaThorpe,

    kDBPerMKHzFrancGarr,
    kParamsLoseFrancGarr,
    kDBPerMFrancGarr,
    kNepersPerMFrancGarr,
    kQualityFactorFrancGarr,
    kDbPerLambdaFrancGarr,
};
enum class BoundaryShapeMode
{
    kCurveShort,
    kCurveLong,
    kLinearShort,
    kLinearLong,

    kNone,
};
enum class BoundaryCondition
{
    kRigid,
    kVacuum,
    kFile,
    kHalfSpace,
    kGrain,

};
class BeamOptions
{
public:
    enum class BeamKind
    {
        kGeometricCartesian,
        kGeometricRayCentered,
        kGaussianCartesian,
        kGaussianRayCentered,
        kGaussianSimple,

        kCervenyCartesian,
        kCervenyRayCentered,
    };

    enum class BeamWidthKind
    {
        kSpaceFilling,
        kMinimum,
        kWKB,
        kCerveny,
        kNone,
    };

    enum class BeamCurvatureKind
    {
        kDouble,
        kSingle,
        kZero,
    };

    enum class BeamShiftKind
    {
        kShift,
        kNone,
    };

    void SetBeamType(BeamKind type)
    {
        this->m_beamType = type;

        if (type == BeamKind::kCervenyCartesian || type == BeamKind::kCervenyRayCentered) {
            this->m_beamWidthType = BeamWidthKind::kMinimum;
            this->m_beamCurvatureType = BeamCurvatureKind::kSingle;
        }
    }

    BeamKind GetBeamType() const { return this->m_beamType; }

    void SetBeamWidthType(BeamWidthKind widthType) { this->m_beamWidthType = widthType; }

    BeamWidthKind GetBeamWidthType() const { return this->m_beamWidthType; }

    void SetBeamCurvatureType(BeamCurvatureKind curvatureType) { this->m_beamCurvatureType = curvatureType; }

    BeamCurvatureKind GetBeamCurvatureType() const { return this->m_beamCurvatureType; }

    void SetBeamShiftType(BeamShiftKind shiftType) { this->m_beamShiftType = shiftType; }

    BeamShiftKind GetBeamShiftType() const { return this->m_beamShiftType; }

private:
    BeamKind m_beamType;
    BeamWidthKind m_beamWidthType;
    BeamCurvatureKind m_beamCurvatureType;
    BeamShiftKind m_beamShiftType;
};
enum class RunMode
{
    kRay,
    kEigenRay,
    kArrivals,
    kEigenRayArrivals,
    kCoherent,
    kIncoherent,
    kSemiCoherent,
};
enum class SourceMode
{
    kPoint,
    kLine,
};
enum class GridMode
{
    kRectangular,
    kIrregular,
};
struct BoxCoordinates
{
    double r;

    double x;

    double y;

    double z;
};
struct BeamStructure
{
    int nBeams;

    int nimage;

    int iBeamWindow;

    double deltas;

    double epsMultiplier = 1;

    double rLoop;

    char component;

    BeamOptions beamType;

    RunMode runType;

    SourceMode sourceType;

    GridMode gridType;

    BoxCoordinates box;
    bool autoDeltas;
    bool convertRange;  ///< true 时输入距离由 km 转换为 m；false 时输入已为 m。
};
struct Ray2DPoint
{
    int numTopBnc;

    int numBotBnc;

    Vector2d x;

    Vector2d t;

    Vector2d p;

    Vector2d q;

    double c;

    double amp;

    double phase;  ///< 单位：rad。

    std::complex<double> tau;
};
struct RayID
{
    int iSz, iFreq, iAlpha;
    double alpha;

    double srcDeclAngle, srcAzimAngle;
};
struct CoordinateAxes
{
    VectorXd r;
    VectorXd x;
    VectorXd y;
    VectorXd z;
};
struct SSPStructure
{
    int nPts;

    int nr;

    int nx;

    int ny;

    int nz;

    VectorXd z;

    VectorXd rho;

    VectorXcd c;

    VectorXcd cz;

    VectorXcd n2;

    VectorXcd n2z;

    MatrixXcd cSpline;

    MatrixXcd cCoef;

    MatrixXcd csWork;

    MatrixXd cMat;

    MatrixXd czMat;

    std::vector<MatrixXd> cMat3;

    std::vector<MatrixXd> czMat3;

    CoordinateAxes seg;

    SspMode type;

    AttenuationMode attenUnit;

    VectorXd alphaR;
    VectorXd alphaI;
    VectorXd betaR;
    VectorXd betaI;
    bool is2D = false;
};
struct SSPOutput
{
    double crr, crz, czz;
    Vector2d gradc;
    double rho;
    std::complex<double> c;
};
struct HSInfo
{
    double alphaR;

    double alphaI;

    double betaR;

    double betaI;

    std::complex<double> cP;

    std::complex<double> cS;

    double rho;

    double depth;  ///< 单位：m。

    BoundaryCondition bc;
    double mz;
};
struct BdryPt2
{
    HSInfo hs;
};
struct BdryType
{
    BdryPt2 top;

    BdryPt2 bot;
};
struct Position
{
    int nSx;

    int nSy;

    int nSz;

    int nRz;

    int nRr;

    int ntheta;

    int nRzPerRange;

    double deltaR;

    double deltaTheta;

    VectorXd sz;

    VectorXd rr;

    VectorXd rz;

    VectorXd theta;
    bool isLinspaceRr = false;
    bool isLinspaceRz = false;
    bool isLinspaceSz = false;
};
struct AnglesStructure
{
    int nalpha = 0;

    int nbeta = 1;

    int iSingleAlpha = 0;

    double dalpha;

    VectorXd alpha;
    bool convertAngles;  ///< true 时输入角度由度转换为 rad；false 时输入已为 rad。
    bool isLinspace = false;
};
struct HSInfo2
{
    double alphaR;

    double alphaI;

    double betaR;

    double betaI;

    std::complex<double> cP;

    std::complex<double> cS;

    double rho;

    double depth;  ///< 单位：m。

    char bc;
};
struct BdryPt
{
    Vector2d x;

    Vector2d t;

    Vector2d n;

    Vector2d nodet;

    Vector2d noden;

    double len;

    double kappa;

    double dx;

    double dxx;

    double dss;

    HSInfo2 hs;
};
struct ReflectionCoefficient
{
    double theta;
    double r;
    double phi;
};
struct SrcBmPat
{
    int nsbpPts;

    std::string sbpFlag;

    VectorXd theta;
    VectorXd pat;
};
struct InfluenceRayInfo
{
    RayID init;
    double dalpha;

    double c0;
    std::complex<double> epsilon1, epsilon2;
    Vector2d xs;
    double freq0, omega;
    double radMax;
    double beamWindow;
    int32_t iBeamWindow2;
    double ratio1;
    double rcpQ0, rcpQhat0;

    double phase;  ///< 单位：rad。
    double qOld;
    Vector2d rayn1, rayn2;
    Vector2d x;
    std::complex<double> gamma;
    bool lastValid;
    int32_t kmah;
    int32_t ir;
    double rho0;
};
struct FreqInfo
{
    double freq;

    int nfreq;

    VectorXd freqvec;

    VectorXd weights;
};
struct TxVerticalArrayConfig
{
    bool enable = false;
    std::vector<double> elementDepths;  ///< 单位：m。
    double centerDepth = 0.0;
    double elementSpacing = 0.0;  ///< 单位：m。
    int elementCount = 0;
    double steerAngle = 0.0;  ///< 单位：度。
    bool normalizePower = true;
    std::string amplitudeWindow = "Uniform";
    int phaseSign = -1;
};
struct TxArrayElement
{
    double depth = 0.0;  ///< 单位：m。
    double amplitude = 1.0;
    double phase = 0.0;  ///< 单位：rad。
    double soundSpeed = 0.0;
    std::complex<double> weight = {1.0, 0.0};
};
struct ReflectionCoefInfo
{
    Matrix<ReflectionCoefficient, 1, Dynamic> rTop;

    Matrix<ReflectionCoefficient, 1, Dynamic> rBot;
    bool convertAngles = false;  ///< true 时输入角度由度转换为 rad；false 时输入已为 rad。
};
struct EngineParameters
{
    std::function<bool()> shouldStop;

    std::string title;

    FreqInfo* freqinfo;

    int nMedia;

    Position* pos;

    BeamStructure* beam;

    SSPStructure* ssp;

    AnglesStructure* angles;

    BdryType* bdry;

    Matrix<BdryPt, 1, Dynamic> top, bot;

    int natiPts;

    ReflectionCoefInfo reflectionCoef;

    int nbtyPts;

    bool isTopSet, isBotSet;

    BoundaryShapeMode atiType;

    BoundaryShapeMode btyType;

    SrcBmPat* sbp;

    AttenuationMode attenUnit;

    int numberToEcho = 21;

    std::complex<double> epsilon;

    double iBeamWindow2;

    double radMax;

    double ft;

    bool isVelocity = false;

    TxVerticalArrayConfig txVerticalArray;
};
struct EngineOutput
{
    std::vector<std::complex<float>> pressure;
    std::vector<std::complex<float>> arrayPressure;
    std::vector<TxArrayElement> arrayElements;
};
struct BoundaryState
{
    std::complex<double> topCp{};
    std::complex<double> topCs{};
    double topRho = 0.0;
    std::complex<double> bottomCp{};
    std::complex<double> bottomCs{};
    double bottomRho = 0.0;
};
struct SolverCanceled
{
};

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_PARAMETERS_H
