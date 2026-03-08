#ifndef TRACE_H
#define TRACE_H
#include "bhc_params.h"
#include "sspMod.h"
#include "boundry.h"
#include "step.h"
#include "influence.h"

//Reflect写在这里
void Reflect2D(const parameters &params, Ray2DPoint &oldPoint,Ray2DPoint &newPoint,bool isTop, Vector2d tBdry, Vector2d nBdry,
               double kappa, int &iSegz, int &iSegr);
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

//单射线引起的声压计算
bool MainFieldMode(RayID &rinit,std::complex<float>*uAllSource,std::complex<float>*vAllSource,std::complex<float>*hAllSource,
    EigenInfo *eigen,ArrInfo &arrInfo,const parameters &params);





int findroot(VectorXd &SBP_theta,double SrcDeclAngle);//// findroot logic goes here

#endif