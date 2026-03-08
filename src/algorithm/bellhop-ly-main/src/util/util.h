#ifndef UTIL_HPP
#define UTIL_HPP
#include "bhc_params.h"


void linspace(double a, double b, int n, Eigen::VectorXd &x);
void SubTab(VectorXd &x, int Nx);
void Sort(VectorXd &x, int N);

int GetNumJobs(const Position *Pos, const AnglesStructure *Angles);//获取任务量
bool GetJobIndex(RayID &rinit,int Job,const Position *Pos, const AnglesStructure *Angles);//获取任务索引
size_t GetFieldAddr(int32_t isz, int32_t id, int32_t ir,const Position *Pos);//获取场的地址


double spacing(double const& x);
bool isSmallValue(double delta, double ref,bool const_thresh);//计算是否为小值
int32_t BinarySearchGT(const Eigen::VectorXd& vec, double target); //二分查找大于target的元素的索引

//运行模式
bool is_MODE_Ray(const BeamStructure &beam);
bool is_MODE_EigenRay(const BeamStructure &beam);
bool is_MODE_Arrivals(const BeamStructure &beam);
bool is_MODE_Incoherent(const BeamStructure &beam);
bool is_MODE_Coherent(const BeamStructure &beam);
bool is_MODE_SemiCoherent(const BeamStructure &beam);




//Influence计算类型
bool is_CervenyInfl(const BeamStructure &beam);
bool is_GeometricInfl(const BeamStructure &beam);
bool is_SGBInfl(const BeamStructure &beam);
bool is_CartesianInfl(const BeamStructure &beam);
bool is_RayCenInfl(const BeamStructure &beam);
bool is_HatGeomInfl(const BeamStructure &beam);
bool is_GaussianGeomInfl(const BeamStructure &beam);


std::complex<float> cpxd2cpxf(const std::complex<double> &a);
std::complex<double> cpxf2cpxd(const std::complex<float> &a);








#endif // UTIL_HPP




