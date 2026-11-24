#ifndef INFLUENCE_H
#define INFLUENCE_H

#include "bhc_params.h"
#include "util.h"
#include  "sspMod.h"
#include "arr.h"
#include "atomics.h"

bool Init_Influence(InfluenceRayInfo&inflray,const Ray2DPoint &point0,RayID &rinit,
    const Vector2d &gradc,const Position&pos,const AnglesStructure&angles,const BeamStructure&beam,
    SSPStructure &ssp,double freq,
    int &iSegr,int&iSegz);//初始化Influence起点

bool Step_InfluenceCervenyRayCen(const Ray2DPoint &point0,const Ray2DPoint &point1,
    InfluenceRayInfo &inflray,int is,std::complex<double> *uAllSources,
    const BdryType *Bdry,const Position&pos,const BeamStructure&Beam);

bool Step_InfluenceCervenyCart(const Ray2DPoint &point0,const Ray2DPoint &point1,
    InfluenceRayInfo &inflray,std::complex<float> *uAllSources,
    const BdryType *Bdry,SSPStructure &ssp,
    int &iSegr,int& iSegz,double freq,
    const Position&pos,const BeamStructure&beam);


bool InfluenceGeoCore(double s,double n1,double n2,const Vector2d &dq,const std::complex<double> &dtau,
    int ir,int iz,int is,const Ray2DPoint &point0,const Ray2DPoint &point1,
    double RcvrDeclAngle,double RcvrAzimAngle,
    const InfluenceRayInfo &inflray,std::complex<float> *uAllSources,std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const Position&pos,const BeamStructure&beam,EigenInfo &eigen,ArrInfo &arrInfo,bool is_Veclocity);

bool Step_InfluenceGeoRayCen(
    const Ray2DPoint &point0, const Ray2DPoint &point1, InfluenceRayInfo &inflray,
    int32_t is, std::complex<float> *uAllSources, std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const Position *Pos, const BeamStructure &Beam,EigenInfo &eigen, ArrInfo &arrinfo,bool is_Veclocity);


bool Step_InfluenceGeoCart(
    const Ray2DPoint &point0, const Ray2DPoint &point1, InfluenceRayInfo &inflray,
    int32_t is, std::complex<float> *uAllSources, std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const Position *Pos, const BeamStructure *Beam,EigenInfo *eigen, ArrInfo *arrinfo,bool is_Veclocity);


bool Step_InfluenceSGB(
    const Ray2DPoint &point0, const Ray2DPoint &point1,
    InfluenceRayInfo &inflray, int32_t is, std::complex<float> *uAllSources, std::complex<float> *vAllSources, std::complex<float> *hAllSources, 
    const Position *Pos,const BeamStructure *Beam, EigenInfo *eigen, ArrInfo *arrinfo,bool is_Veclocity);

bool Step_Influence(
    const Ray2DPoint &point0, const Ray2DPoint &point1, InfluenceRayInfo &inflray,
    int32_t is, std::complex<float>*uAllSources, std::complex<float> *vAllSources,std::complex<float> *hAllSources,
    const BdryType *Bdry,SSPStructure *ssp, const Position *Pos, const BeamStructure *Beam,
    int &iSegr,int &iSegz, double &freq,
    EigenInfo *eigen, ArrInfo *arrinfo,bool is_Veclocity);


void ScalePressure(double Dalpha,double c,std::complex<double>epsilon1,
    std::complex<double>epsilon2,VectorXd r,std::complex<float> *uAllSources,
    int Nz,int Nr,double freq,const BeamStructure *Beam);

//叠加贡献
void ApplyContribution(std::complex<float>*uAllSources,std::complex<float>*vAllSources,std::complex<float>*hAllSources,
    double s,double cnst,double w,double omega,std::complex<double> delay,double phaseInt,double RcvrDeclAngle, double RcvrAzimAngle,
    int ir,int iz,int is,const InfluenceRayInfo &inflray,const Ray2DPoint &point0,const Ray2DPoint &point1,
    const Position&pos,const BeamStructure&beam,EigenInfo &eigen,ArrInfo &arrInfo,bool is_Veclocity);


void RecordEigenHit(int ir,int iz,int is, const RayID &rinit,EigenInfo *eigenInfo);//记录本次击中点的特征信息
void AddToField(
    std::complex<float>*uAllSources, const std::complex<float> &dfield, int32_t ir, int32_t iz,
    const InfluenceRayInfo &inflray, const Position *Pos);

void ScalePressure(double Dalpha,double c,VectorXd &r,std::complex<float> *uSingleSource,
    int NRz,int Nr,double freq,const BeamStructure *Beam);



bool IsDuplicatePoint(const Ray2DPoint &point0, const Ray2DPoint &point1, bool const_thresh); //判断两个点是否重复
// 查询有序接收距离轴上的前驱索引；早于首接收点返回 -1。
int LastReceiverAtOrBefore(double range, const Position& position);
void AdjustSigma(double &sigma,const Ray2DPoint&point0, const Ray2DPoint &point1,const InfluenceRayInfo &inflray,const BeamStructure &beam);//调整sigma
double GaussScaleFactor();//计算高斯尺度因子
double QScalar(const Vector2d &q);
double QScalar(const MatrixXd &q);
void Compute_N_R_IR(double &n,double &r,int &ir,const Vector2d &x,const Vector2d&normal,double zR,
                    const Position &Pos) ;//计算N_R_IR三个量

std::complex<double>PickEpsilon(double omega,double c,const Vector2d &gradc,double angle,double Dangle,
                                const BeamStructure &beam);

std::complex<double>Compute_gamma(const Ray2DPoint &point,const std::complex<double>&pB,
                            const std::complex<double> &qB,SSPStructure &SSP,double freq,
                            int &iSegr,int&iSegz);

void Compute_eps_pB_qB(std::complex<double> &eps,std::complex<double> &pB,std::complex<double> &qB,const Ray2DPoint &point,
                        const InfluenceRayInfo &inflray,const BeamStructure &beam);

Vector2d FlipBeamForImage(const Vector2d &x,int image,const BdryType *Bdry);
Vector2d FlipNormalForImage(const Vector2d &rayn, int32_t image);

double FinalPhase(const Ray2DPoint &point,const InfluenceRayInfo &inflray,double q);
bool IsAtCaustic(const InfluenceRayInfo &inflray, double q, bool qleq0);
void IncPhaseIfCaustic(InfluenceRayInfo &inflray, double q, bool qleq0);
void ReceiverAngles(double &RcvrDeclAngle, double &RcvrAzimAngle, const Vector2d &rayt,
    const InfluenceRayInfo&inflray);






double Hermite(double x, double x1, double x2);
void BranchCut(std::complex<double> q1C, std::complex<double> q2C, Beam_Mode::Beam_Width_Type Beam_Width_Type, int &KMAH);


#endif // INFLUENCE_H
