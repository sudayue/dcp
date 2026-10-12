#ifndef DCP_ACOUSTIC_ENGINE_TRACE_H
#define DCP_ACOUSTIC_ENGINE_TRACE_H

#include "Boundary.h"
#include "EngineParameters.h"
#include "Influence.h"
#include "SoundSpeed.h"
#include "Step.h"

namespace dcp::acoustic::engine {

void Reflect2D(
    const EngineParameters& params, Ray2DPoint& oldPoint, Ray2DPoint& newPoint, bool isTop, Vector2d tBdry,
    Vector2d nBdry, double kappa, int& iSegz, int& iSegr, std::complex<double> halfSpaceCp,
    std::complex<double> halfSpaceCs, double halfSpaceDensity
);

void InterpolateReflectionCoefficient(ReflectionCoefficient& rInt, Matrix<ReflectionCoefficient, 1, Dynamic>& r);

void Distances2D(
    Vector2d rayx, Vector2d topx, Vector2d botx, Vector2d topn, Vector2d botn, Vector2d& dTop, Vector2d& dBot,
    double& distTop, double& distBot
);

/** @brief 单射线推进及声压贡献；固定参数和当前线程缓冲借用到 Accumulate 返回。
 * 每个对象只累加一次，状态不在线程之间共享，声压合并仍由 TlSolver 按原顺序完成。
 */
class RayTrace
{
public:
    RayTrace(RayID ray, std::complex<float>* pressure, const EngineParameters& params);
    bool Accumulate();

private:
    bool Initialize();
    bool Advance();
    bool ShouldTerminate();
    RayID m_ray;
    std::complex<float>* m_pressure;
    const EngineParameters& m_params;
    BoundaryState m_boundary;
    Vector2d m_source;
    Vector2d m_gradient;
    int m_topSegment = 0;
    int m_bottomSegment = 0;
    int m_depthSegment = 0;
    int m_rangeSegment = 0;
    Vector2d m_topSegmentRange;
    Vector2d m_bottomSegmentRange;
    Vector2d m_topDisplacement;
    Vector2d m_bottomDisplacement;
    double m_beginTopDistance = 0.0;
    double m_beginBottomDistance = 0.0;
    double m_endTopDistance = 0.0;
    double m_endBottomDistance = 0.0;
    bool m_topReflection = false;
    bool m_bottomReflection = false;
    Ray2DPoint m_point;
    Ray2DPoint m_nextPoint;
    Ray2DPoint m_reflectedPoint;
    InfluenceRayInfo m_influence;
    int32_t m_step = 0;
    int32_t m_steps = 0;
    bool m_bounced = false;
};

/** @brief 升序角度轴中严格较大点的前一索引；低于首点返回 -1，空轴或达到末点返回 0。 */
int FindRoot(const VectorXd& sbpTheta, double srcDeclAngle);

}  // namespace dcp::acoustic::engine

#endif  // DCP_ACOUSTIC_ENGINE_TRACE_H
