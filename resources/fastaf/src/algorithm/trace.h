#ifndef TRACE_H
#define TRACE_H
#include "bhc_params.h"
#include "sspMod.h"
#include "boundry.h"
#include "step.h"
#include "influence.h"

// 海面反射损失
double RoughSurfaceCoherentFactorLimited(double freq, double soundSpeed,
                                         double grazingAngle,
                                         double rmsSurfaceHeight);
//Reflect写在这里
void Reflect2D(const parameters &params, Ray2DPoint &oldPoint, Ray2DPoint &newPoint, bool isTop, Vector2d tBdry, Vector2d nBdry,
               double kappa, int &iSegz, int &iSegr, const std::complex<double> tem_cP, const std::complex<double> tem_cS, const double tem_rho);
//对反射系数线性插值，属于Reflect
void InterpolateReflectionCoefficient(ReflectionCoef& RInt,Matrix<ReflectionCoef,1,Dynamic>&R);

//trace函数
void Distances2D(Vector2d rayx, Vector2d Topx, Vector2d Botx, Vector2d Topn, Vector2d Botn, Vector2d &dTop, Vector2d &dBot,double &DistTop, double &DistBot);


//初始化声线输入
bool RayInit(RayID &rInit,Vector2d &xs,Ray2DPoint &point0,Vector2d &gradc,double &rho,
    int &IsegTop,int &IsegBot,
    Vector2d &rTopSeg,Vector2d &rBotSeg,
    Vector2d &dEndTop, Vector2d &dEndBot,
    double &DistBegTop, double &DistBegBot,
    const parameters &params);

bool RayUpdate(Ray2DPoint &oldPoint, Ray2DPoint &newPoint, Ray2DPoint &new_newPoint,Vector2d &gradc,
    int &IsegTop,int &IsegBot,
    Vector2d &rTopSeg,Vector2d &rBotSeg,
    Vector2d &dEndTop, Vector2d &dEndBot,
    double &DistBegTop, double &DistBegBot,
    double &DistEndTop, double &DistEndBot,
    int &iSegz, int &iSegr,
    bool &isTopRefl, bool &isBotRefl,
    const parameters &params); //更新声线输入，求解声线单步，方便后续的声压并行计算


bool RayTerminate(Ray2DPoint &Point, int &Nsteps,int is, 
    double &DistBegTop, double &DistEndTop, double &DistBegBot, double &DistEndBot,
    const parameters &params); //判断声线是否终止，若终止则返回true，否则返回false

//单射线计算
bool RayMainMode(RayID &rinit,Ray2DPoint *rayMem,int &Nsteps,const parameters &params);

/**
 * @brief 根据反射点前后状态构造一条混响碰撞事件。
 *
 * eventPoint 表示应用边界反射前的碰撞状态，afterPoint 表示反射后的状态；函数
 * 计算掠射角、幅相变化、边界法切向和底质参数，但不计算最终混响级。
 */
ReverbRayEvent BuildReverbEvent(const RayID &rinit, int rayId, int eventIndex,
    bool isTopRefl, const Ray2DPoint &beforePoint, const Ray2DPoint &eventPoint,
    const Ray2DPoint &afterPoint, const BdryPt &boundary, const parameters &params,
    ReverbEventSource source);

/**
 * @brief 从完整 Ray 轨迹中提取海面/海底反射事件。
 *
 * 通过相邻点的 NumTopBnc/NumBotBnc 增量识别碰撞，供独立 ReverbRay 模式使用。
 * 该函数应在 CompressRay() 之前调用，否则压缩可能丢失碰撞前后状态。
 */
void ExtractReverbEventsFromRayPath(const RayID &rinit, int rayId,
    const Ray2DPoint *rayMem, int nSteps, const parameters &params,
    std::vector<ReverbRayEvent> &events, ReverbEventSource source);

/**
 * @brief 计算单根声线对声场的贡献，并可选同步采集 TL 路径混响事件。
 *
 * legacyRayCollisions 仅供旧 Need_ResRL 文件兼容，普通业务传 nullptr；
 * reverbEvents 为空时完全按普通 C/I/S 路径运行，非空时在同一次追迹的反射点
 * 追加新版混响事件，因此不需要额外运行 RayMainMode()。rayId 只用于事件追溯。
 */
bool MainFieldMode(RayID &rinit,std::complex<float>*uAllSource,std::complex<float>*vAllSource,std::complex<float>*hAllSource,
    EigenInfo *eigen,ArrInfo &arrInfo,const parameters &params,
    std::vector<RayCollison>* legacyRayCollisions = nullptr,
    std::vector<ReverbRayEvent>* reverbEvents = nullptr, int rayId = -1);

// 针对到达结构的计算
// bool MainFieldMode_arr(RayID &rinit,std::complex<float>*uAllSource,std::complex<float>*vAllSource,std::complex<float>*hAllSource,
//     EigenInfo *eigen,ArrInfo &arrInfo,const parameters &params,Ray2DPoint *rayMem,int &Nsteps);





int findroot(VectorXd &SBP_theta,double SrcDeclAngle);//// findroot logic goes here

#endif
