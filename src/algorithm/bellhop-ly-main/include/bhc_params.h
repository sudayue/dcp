#ifndef PARAMS_H
#define PARAMS_H
#include <vector>
#include <string>
#include <complex>
#include <fstream>
#include <Eigen/Dense>
#include <iostream>
#include <memory>
#include <float.h>
#include "nlohmann/json.hpp"


#define SQ(a) ((a) * (a)) // Square
using namespace std;
using namespace Eigen;
//using namespace nlohmann;

#define _Order_json 1 // 1表示使用ordered_json，0表示使用json
#ifdef _Order_json
#define bhc_json nlohmann::ordered_json
#else
#define bhc_json nlohmann::json
#endif




// @brief 定义了一些常量
constexpr double pi = 3.14159265358979323846;
constexpr bool ThreeD = false;
constexpr double RadDeg = 180 / pi;
constexpr double DegRad = pi / 180;
constexpr double c0 = 1500;
constexpr double HUGE1 = 1.0e8;
constexpr int MaxN = 5e4;
constexpr double PhaseTol = 0.05;
constexpr int ArrivalsStorage = 2000000;
constexpr int MinNArr = 10;
constexpr int MaxSSP = 1001;
constexpr int MaxNRayPoints = 500000;
constexpr std::complex<float> I1(0, 1);


//选项的枚举

//ssp类型
enum class SSP_Mode {
    MODE_N_n2Linear,//N2 线性插值；
    MODE_C_cLinear,//C-线性插值；                 ——默认
    MODE_P_cPCHIP,//分段三次埃尔米特插值多项式
    MODE_S_cCubic,//三次样条插值；
    MODE_A_Analytic,
    MODE_Q_Quad,//声速场二次逼近；要输入ssp矩阵
};

//衰减选项
enum class Atten_Mode {
    MODE_F_dB_per_m_kHz,//衰减单位采用(dB/m)kHz；
    MODE_L_params_lose,//衰减单位采用参数损失；
    MODE_M_dB_per_m,//衰减单位采用 dB/m；
    MODE_N_Nepers_per_m,//衰减单位采用 Nepers/m；
    MODE_Q_Quality_Factor,//衰减单位采用 Q 因子；
    MODE_W_db_per_lambda,//衰减单位采用 dB/λ(波长) ——默认

    //描述水体Thorpe体积衰减系数（用的比较少）
    MODE_FT_dB_per_m_kHz,//衰减单位采用(dB/m)kHz；
    MODE_LT_params_lose,//衰减单位采用参数损失；
    MODE_MT_dB_per_m,//衰减单位采用 dB/m；
    MODE_NT_Nepers_per_m,//衰减单位采用 Nepers/m；
    MODE_QT_Quality_Factor,//衰减单位采用 Q 因子；
    MODE_WT_db_per_lambda,//衰减单位采用 dB/λ(波长)

    //Franc_Garr（用的比较少）
    MODE_FF_dB_per_m_kHz,//衰减单位采用(dB/m)kHz；
    MODE_LF_params_lose,//衰减单位采用参数损失；
    MODE_MF_dB_per_m,//衰减单位采用 dB/m；
    MODE_NF_Nepers_per_m,//衰减单位采用 Nepers/m；
    MODE_QF_Quality_Factor,//衰减单位采用 Q 因子；
    MODE_WF_db_per_lambda,//衰减单位采用 dB/λ(波长)
};

//边界输入类型（ati，bty）
enum class bdryType_Mode {
    MODE_CS_Curve_Short, // 曲线插值和短输入
    MODE_CL_Curve_Long, // 曲线插值和长输入
    MODE_LS_Curve_Short, // 分段线性插值和短输入    ——默认
    MODE_LL_Curve_Long, // 分段线性插值和长输入

    MODE_NONE, // 无边界输入                         ——默认
};

//边界条件类型
enum class BC_Mode {
    MODE_R_Rigid, // 刚性边界条件
    MODE_V_Vacuum, // 真空                       ——默认
    MODE_F_File, // 从文件读取边界条件
    MODE_A_Half_space, // 半空间边界条件
    MODE_G_Grain, // 粒子边界条件

};

//射线类型
class Beam_Mode{
public:
    //射线类型
    enum class Beam_Type {
        MODE_G_Geometric_Cartesian, // Geometric hat beams in Cartesian coordinates 笛卡尔坐标系        ——默认
        MODE_g_Geometric_rayCentered, // Geometric hat beams in ray-centered coordinates 射线中心坐标系
        MODE_B_Gaussian_Cartesian, // Geometric Gaussian beams in Cartesian coordinates 笛卡尔坐标系
        MODE_b_Gaussian_rayCentered, // Geometric Gaussian beams in ray-centered coordinates 射线中心坐标系
        MODE_S_Gaussian_Simple, // Simple Gaussian beams 

        //选择这两个才需要设置后续(射线宽度控制和曲率变化)
        MODE_C_Cerveny_Cartesian, // Cerveny Gaussian beams in Cartesian coordinates 笛卡尔坐标系
        MODE_R_Cerveny_rayCentered, // Cerveny Gaussian beams in ray-centered coordinates 射线中心坐标系
    };

    //选了C R 必须得填这两个
    //射线宽度控制
    enum class Beam_Width_Type {
        MODE_F_Space_Filling, // 空间填充
        MODE_M_Minimum_Width,// 最小宽度
        MODE_W_WKB, // WKB射线
        MODE_C_Cerveny, // Cerveny 射线
        MODE_None, // 无宽度控制     ——默认
    };
    //controls curvature changes on boundary reflections 控制边界反射的曲率变化
    enum class Beam_Curvature_Type {
        MODE_D_Double, // 双倍
        MODE_S_Single, // 单倍  ——默认  
        MODE_Z_Zero, // 零曲率  
    };

    // Beam characteristics
    enum class Beam_Shift_Type {
        MODE_S_Shift,// 位移
        MODE_N_None, // 无位移      ——默认
    };

    // 设置和获取 Beam_Type
    void setBeamType(Beam_Type type) {
        this->beamType = type;
        // 如果选择了 MODE_C_Cerveny_Cartesian 或 MODE_R_Cerveny_rayCentered，则需要设置宽度控制和曲率变化
        if (type == Beam_Type::MODE_C_Cerveny_Cartesian || type == Beam_Type::MODE_R_Cerveny_rayCentered) {
            // 自动设置默认值
            this->beamWidthType = Beam_Width_Type::MODE_None;
            this->beamCurvatureType = Beam_Curvature_Type::MODE_D_Double;
        }
    }

    Beam_Type getBeamType() const {
        return this->beamType;
    }

    // 设置和获取 Beam_Width_Type
    void setBeamWidthType(Beam_Width_Type widthType) {
        this->beamWidthType = widthType;
    }

    Beam_Width_Type getBeamWidthType() const {
        return this->beamWidthType;
    }

    // 设置和获取 Beam_Curvature_Type
    void setBeamCurvatureType(Beam_Curvature_Type curvatureType) {
        this->beamCurvatureType = curvatureType;
    }

    Beam_Curvature_Type getBeamCurvatureType() const {
        return this->beamCurvatureType;
    }

    // 设置和获取 Beam_Shift_Type
    void setBeamShiftType(Beam_Shift_Type shiftType) {
        this->beamShiftType = shiftType;
    }

    Beam_Shift_Type getBeamShiftType() const {
        return  this->beamShiftType;
    }

private:
    Beam_Type beamType;
    Beam_Width_Type beamWidthType;
    Beam_Curvature_Type beamCurvatureType;
    Beam_Shift_Type beamShiftType;
};

//运行模式选择
enum class Run_Mode {
    MODE_R_Ray,// 射线模式             ——默认
    MODE_E_EigenRay,// 本征声线
    MODE_A_Arrivals,// 到达结构
    MODE_C_Coherent_TL,//相干传播损失
    MODE_I_Incoherent_TL,//非相干传播损失
    MODE_S_SemiCoherent_TL,//半相干传播损失
};

//声源类型
enum class Source_Mode {
    MODE_R_Point, // 点源 ———默认
    MODE_X_Line, // 线源
};

//接收网格类型
enum class Grid_Mode {
    MODE_R_Rectangular, // 矩形网格    ——默认
    MODE_I_Irregular, // 不规则网格
};








// @brief Beam.Box 在bellhop中定义了r和z上的最大计算范围，在bellhop3D中定义了x,y和z上的最大计算范围
struct rxyz {
    // @brief 距离(二维r-z笛卡尔坐标系)
    double r;
    // @brief x方向位置(三维x-y-z笛卡尔坐标系)
    double x;
    // @brief y方向位置(三维x-y-z笛卡尔坐标系)
    double y;
    // @brief z方向位置(二维r-z和三维x-y-z笛卡尔坐标系通用)
    double z;
};

// @brief BeamStructure 定义了一些波束参数
struct BeamStructure {
    // @brief 波束数
    int NBeams;
    // @brief 未知
    int Nimage;
    // @brief 声线步长
    // int Nsteps;
    // @brief 波数宽度
    int iBeamWindow;
    // @brief 声线步长
    double deltas;
    // @brief epsilon乘子
    double epsMultiplier = 1;
    // @brief 距离循环
    double rLoop;
    // @brief 声压或者位移
    char Component; // @brief Pressure or displacement
    // @brief 波束类型
    Beam_Mode BeamType;
    // @brief 运行模式
    Run_Mode RunType;
    // @brief 声源模式
    Source_Mode SourceType;
    // @brief 网格模式
    Grid_Mode GridType;

    // @brief 计算箱体大小
    rxyz Box; // @brief Assuming rxyz is a struct or class type in C++
    bool autoDeltas ; // @brief 自动计算步长
    bool is_km; // @brief 是否是千米单位
};

// @brief 2D射线结构体
struct Ray2DPoint {
    // @brief 碰顶次数
    int NumTopBnc;
    // @brief 碰底次数
    int NumBotBnc;
    // @brief 声线坐标
    Vector2d x;
    // @brief 声线方向慢量
    Vector2d t;
    // @brief 声线动量
    Vector2d p;
    // @brief 声线动量导数
    Vector2d q;
    // @brief 声线位置声速
    double c;
    // @brief 声线幅度
    double Amp;
    // @brief 声线相位
    double Phase;
    // @brief 时延
    std::complex<double> tau;
};

//声线的ID标识符,二维
struct RayID{
    int iSz, iFreq,iAlpha; //第i个声源，第i个频率,第i个声线
    double alpha;
    //double beta;
    double SrcDeclAngle,SrcAzimAngle;
};



struct rxyz_vector {
    VectorXd r;
    VectorXd x;
    VectorXd y;
    VectorXd z;
};


// @brief 声速剖面结构体
struct SSPStructure {
    // @brief 声速剖面点数
    int NPts;
    // @brief 距离点数
    int Nr;
    // @brief x 方向点数
    int Nx;
    // @brief y 方向点数
    int Ny;
    // @brief z 方向点数
    int Nz;
    // @brief 深度向量
    VectorXd z;
    // @brief 密度向量
    VectorXd rho;
    // @brief 声速向量
    VectorXcd c;
    // @brief 声速对z方向导数
    VectorXcd cz;
    // @brief 折射率平方向量
    VectorXcd n2;
    // @brief 折射率平方对z导数
    VectorXcd n2z;
    // @brief 声速三次样条系数矩阵
    MatrixXcd cSpline;
    // @brief PCHIP 系数
    MatrixXcd cCoef;
    // @brief PCHIP 系数
    MatrixXcd CSWork;
    // @brief 2 维声速矩阵
    MatrixXd cMat;
    // @brief 二维声速对 z 方向导数
    MatrixXd czMat;
    // @brief 三维声速矩阵
    std::vector<MatrixXd> cMat3;
    // @brief 三维声速对 z 方向导数
    std::vector<MatrixXd> czMat3;
    // @brief 将rxyz_vector实例化为Seg结构体（片段Segment）
    rxyz_vector Seg;
    // @brief 声速剖面类型
    SSP_Mode Type;
    // @brief 吸收单位
    Atten_Mode AttenUnit;
    // // @brief betaPowerLaw
    // double betaPowerLaw;
    // // @brief ft
    // double ft;

    VectorXd alphaR; //声速，纵波速度
    VectorXd alphaI; //横波速度
    VectorXd betaR;//纵波衰减
    VectorXd betaI;//横波衰减
    bool is_2D = false; //是否是1D声速剖面 
};


//输入的SSP
struct SSP_1D {
    VectorXd z;
    VectorXd rho;
    VectorXd alphaR;
    VectorXd alphaI;
    VectorXd betaR;
    VectorXd betaI;
};

struct SSP_2D {
    MatrixXd cMat;
    VectorXd z;
    VectorXd rList;
};



//插值完的输出
struct SSPOutput {
    double crr,crz,czz;
    Vector2d gradc;
    double rho;
    std::complex<double> c;
    
};








// @brief 半空间属性结构体
struct HSInfo {
    // @brief 纵波（压缩波P-wave）声速
    double alphaR;
    // @brief 纵波吸收系数
    double alphaI;
    // @brief 横波（剪切波S-wave）声速
    double betaR;
    // @brief 横波吸收系数
    double betaI;
    // @brief P-wave速度
    std::complex<double> cP;
    // @brief S-wave速度
    std::complex<double> cS;
    // @brief 密度
    double rho;
    // @brief 深度
    double Depth;
    // @brief 边界条件类型
    BC_Mode BC;
    double Mz; //设置Grain size才需要
};

struct BdryPt2 {
    // @brief ��HSInfoʵ����ΪHS�ṹ��
    HSInfo HS;
};

struct BdryType {
    // @brief 将BdryPt实例化为Top结构体
    BdryPt2 Top;
    // @brief 将BdryPt实例化为Bot结构体
    BdryPt2 Bot;
};

// @brief 将BdryType实例化为Bdry结构体，Bdry.Top.HS.alphaR，四层结构
//BdryType Bdry;

// @brief 收发位置的结构体
struct Position {
    // @brief 声源x坐标点的数量
    int NSx;
    // @brief 声源y坐标点的数量
    int NSy;
    // @brief 声源z坐标点的数量
    int NSz;
    // @brief 接收器z坐标点的数量
    int NRz;
    // @brief 接收器r坐标点的数量
    int NRr;
    // @brief 声源辐射水平方向角数量
    int Ntheta;
    // @brief 每个距离网格的深度结构个数
    int NRz_per_range;

    // @brief 距离间隔
    double Delta_r;
    // @brief 水平方向角度间隔
    double Delta_theta;

    // VectorXi iSz;
    // VectorXi iRz;
    // @brief 声源点x坐标
    // VectorXd Sx;
    // // @brief 声源点y坐标
    // VectorXd Sy;
    // @brief 声源点z坐标
    VectorXd Sz;

    // @brief 接收器r坐标
    VectorXd Rr;
    // @brief 接收器z坐标
    VectorXd Rz;
    // // @brief 用于插值的权重ws
    // VectorXd ws;
    // // @brief 用于插值的权重wr
    // VectorXd wr;
    // @brief 接收水平方向角
    VectorXd theta;
    bool is_Linspace_Rr = false; //水平是否等间距
    bool is_Linspace_Rz = false; //垂直是否等间距
    bool is_Linspace_Sz = false; //声源是否等间距
};

//// @brief 实例化Position为Pos结构体
//Position Pos; // structure containing source and receiver positions

// @brief 角相关参数结构体
struct AnglesStructure {
    // @brief 掠射角个数
    int Nalpha = 0;
    // @brief 水平方向角个数
    int Nbeta = 1;
    // @brief 跟踪单个掠射角索引，如果该参数为0，就默认跟踪所有角度
    int iSingle_alpha = 0;
    // @brief 跟踪单个水平方向角索引，如果该参数为0，就默认跟踪所有角度
    // int iSingle_beta = 0;

    // @brief 掠射角增量
    double Dalpha;
    // @brief 掠射角可变数组
    VectorXd alpha;
    bool isDeg; //是否是角度制
    bool is_Linspace = false; //是否是等间距的
};

// @brief 实例化AnglesStructure为Angles
// AnglesStructure Angles;

// @brief Struct representing compressional and shear wave speeds/attenuations in user units.
// @brief 用户单位下的纵波和横波速度/衰减结构体
struct HSInfo2 {
    // @brief 纵波（压缩波P-wave）声速
    double alphaR;
    // @brief 纵波吸收系数
    double alphaI;
    // @brief 横波（剪切波S-wave）声速
    double betaR;
    // @brief 横波吸收系数
    double betaI;
    // @brief P-wave速度
    std::complex<double> cP;
    // @brief S-wave速度
    std::complex<double> cS;
    // @brief 密度
    double rho;
    // @brief 深度
    double Depth;
    // @brief 边界条件类型
    char BC;

};

// @brief 边界形状结构体
struct BdryPt {
    // @brief 线段的坐标
    Vector2d x;
    // @brief 线段的切线
    Vector2d t;
    // @brief 线段的外法线
    Vector2d n;
    // @brief 节点处的切线（如果使用曲线坐标选项）
    Vector2d Nodet;
    // @brief 节点处的法线（如果使用曲线坐标选项）
    Vector2d Noden;
    // @brief 线段的长度
    double Len;
    // @brief 线段的曲率
    double Kappa;
    // @brief 深度的一阶导数
    double Dx;
    // @brief 深度的二阶导数
    double Dxx;
    // @brief 沿切线方向的二阶导数
    double Dss;
    // @brief 实例化HSInfo2为HS
    HSInfo2 HS;
};

// @brief 实例化BdryPt为Top和Bot可变数组
// std::vector<BdryPt> Top, Bot;

// @brief 反射系数结构体
struct ReflectionCoef {
    double theta; // 掠射角
    double R;     // 反射系数幅度
    double phi;   // 反射系数相位
};

// @brief 声源指向性图结构体
struct SrcBmPat {
    // @brief 声源指向性图点数
    int NSBPPts;
    // @brief 声源指向性图标志
    std::string SBPFlag;
    // @brief 声源指向性图向量
    VectorXd theta;
    VectorXd pat;
};

struct Arrival {
    int NTopBnc;
    int NBotBnc;
    float SrcDeclAngle;
    float SrcAzimAngle;
    float RcvrDeclAngle;
    float RcvrAzimAngle;
    float A;
    float Phase;
    std::complex<double> delay;
};



//单个接收的到达情况
struct ArrInfo {
    VectorXi NArr; // 到达声线个数数组
    Arrival *Arr; //一维化存储，内存优化较好
    VectorXi MaxNPerSource; // 每个声源最大到达个数
    // @brief 最大到达结构数
    int MaxNArr;
};

struct EigenHit {
    // LP: Number of steps until the ray hit the receiver
    int32_t is;
    // LP: Receiver this hit pertains to
    int32_t  ir, iz;
    // LP: Identifying info to re-trace this ray
    int32_t isz, ialpha;
};

struct EigenInfo {
    int32_t neigen;
    EigenHit *hits;
};



//单声线结果
struct RayResult{
    Ray2DPoint *Ray; //len = MaxNPointsPerRay RayMem的引用
    double SrcDeclAngle; // 声源方位角
    int Nsteps; // 步数
};

struct RayInfo {
    struct RayResult *rayResult;
    Ray2DPoint *RayMem; // 所有声线点的内存，顺序存储，使 RayResult 里面的 Ray 连续
    int RayPointCount;  // 总点数统计
    int NRays;          // N 个声线，可以预先计算的
    int MaxPointsPerRay;// 每个声线最大点数，设置的

    // 构造函数
    RayInfo()
        : rayResult(nullptr), RayMem(nullptr), RayPointCount(0), NRays(0), MaxPointsPerRay(0) {}

    // 拷贝构造函数
    RayInfo(const RayInfo& other) {
        deepCopy(other);
    }

    // 拷贝赋值运算符
    RayInfo& operator=(const RayInfo& other) {
        if (this != &other) { // 防止自赋值
            clear();          // 释放当前资源
            deepCopy(other);
        }
        return *this;
    }

    // 析构函数
    ~RayInfo() {
        clear();
    }

private:
    // 深拷贝实现
    void deepCopy(const RayInfo& other) {
        // 复制简单成员
        RayPointCount = other.RayPointCount;
        NRays = other.NRays;
        MaxPointsPerRay = other.MaxPointsPerRay;

        // 分配 RayMem 内存并复制内容
        if (other.RayMem && RayPointCount > 0) {
            RayMem = new Ray2DPoint[RayPointCount];
            for (size_t i = 0; i < static_cast<size_t>(RayPointCount); ++i) {
                RayMem[i] = other.RayMem[i];
            }
        } else {
            RayMem = nullptr;
        }

        // 分配 RayResult 内存并复制内容
        if (other.rayResult && NRays > 0) {
            rayResult = new RayResult[NRays];
            for (int i = 0; i < NRays; ++i) {
                rayResult[i].SrcDeclAngle = other.rayResult[i].SrcDeclAngle;
                rayResult[i].Nsteps = other.rayResult[i].Nsteps;

                // 设置 RayResult[i].Ray 指向新的 RayMem 区域
                if (other.rayResult[i].Ray) {
                    rayResult[i].Ray = RayMem + (other.rayResult[i].Ray - other.RayMem);
                } else {
                    rayResult[i].Ray = nullptr;
                }
            }
        } else {
            rayResult = nullptr;
        }
    }
    // 清理资源
    void clear() {
        delete[] RayMem;
        delete[] rayResult;
        RayMem = nullptr;
        rayResult = nullptr;
        RayPointCount = 0;
        NRays = 0;
        MaxPointsPerRay = 0;
    }
};

//influence结构体,初始化信息
struct InfluenceRayInfo {
    // LP: Constants.
    RayID init;
    double Dalpha;     // angular spacing
    //double Dbeta;
    double c0;                // LP: c at start of ray
    std::complex<double> epsilon1, epsilon2; // beam constant
    Vector2d xs;          // source
    double freq0, omega;
    double RadMax;
    double BeamWindow;
    int32_t iBeamWindow2;
    double Ratio1; // scale factor (point source vs. line source)
    double rcp_q0, rcp_qhat0;
    // LP: Variables carried over between iterations.
    double phase;
    double qOld;               // LP: Det_QOld in 3D
    Vector2d rayn1, rayn2; // LP: rayn1 was rn, zn in 2D
    Vector2d x;
    std::complex<double > gamma;
    bool lastValid;
    int32_t kmah;
    int32_t ir;
    double rho_0; //密度，算振速用的
};



struct FreqInfo {
    // @brief 频率
    double freq;
    // @brief 频率个数
    int Nfreq;
    // @brief 频率向量
    VectorXd freqvec;
};

struct ReflectionCoefInfo{
    // @brief 顶部反射系数参数
    Matrix<ReflectionCoef, 1, Dynamic> RTop;
    // @brief 底部反射系数参数
    Matrix<ReflectionCoef, 1, Dynamic> RBot;
    bool isDeg = false; // @brief 是否是角度制
};

// @brief 初始化结构体parameters

struct parameters {
    // @brief 标题
    std::string Title;
    
    // @brief 频率信息
    FreqInfo* freqinfo;

    // @brief 媒质数
    int NMedia;
    
    // @brief 声源位置
    Position *Pos;
    
    // @brief 波束参数
    BeamStructure *Beam;
    
    // @brief 声速剖面参数
    SSPStructure *SSP;
    
    // @brief 角度参数
    AnglesStructure* Angles;
    
    // @brief 边界参数
    BdryType* Bdry;
    
    // @brief 边界形状参数
    Matrix<BdryPt, 1, Dynamic> Top, Bot;
    
    // @brief 顶部边界点数
    int NatiPts;
    
    ReflectionCoefInfo ReflectionCoef; // @brief 反射系数参数

    // @brief 底部边界点数
    int NbtyPts;
    
    bool isTopSet, isBotSet; // @brief 是否设置了顶部和底部边界

    // @brief 顶部边界类型
    bdryType_Mode atiType;
    
    // @brief 底部边界类型
    bdryType_Mode btyType;
    
    // @brief 实例化SrcBmPat为SBP
    SrcBmPat* SBP;
    
    // @brief 吸声系数单位
    Atten_Mode AttenUnit;
    
    int Number_to_Echo = 21;
    
    // @brief epsilon
    std::complex<double> epsilon;
    
    // @brief iBeamWindow2
    double iBeamWindow2;
    
    // @brief RadMax
    double RadMax;
    
    // @brief ft
    double ft;
    bool is_Velocity = false; // @brief 是否计算振速
    bool is_outpres; // 是否输出声压
    void *config; // @brief 配置参数
};

//输出结构
struct bhc_output {
    RayInfo rayInfo; //声线信息
    std::complex<float> *u_AllSources; // 声压，一维化存储，内存优化较好
    std::complex<float> *v_AllSources; // 垂直振速，一维化存储，内存优化较好
    std::complex<float> *h_AllSources; // 水平振速，一维化存储，内存优化较好
    ArrInfo arrInfo;// 到达信息
    EigenInfo eigenInfo; // 特征声线信息
    int Bounce_Ray_Count; // 反弹声线数量统计
};

//声场结果输出结构体（内存）
struct Field_output {
    float freq;                 // 频率
    int source_num;             // 声源个数
    int range_num;              // 距离网格个数
    int depth_num;              // 深度网格个数
    std::complex<float>* Data;  // 场数据，声压/垂直/水平振速
    bool isDeepCopy;            // 标记是否是深拷贝

    // 构造函数
    Field_output()
        : freq(0.0f), source_num(0), range_num(0), depth_num(0), Data(nullptr), isDeepCopy(true) {}

    // 拷贝构造函数
    Field_output(const Field_output& other)
        : freq(other.freq), source_num(other.source_num),
          range_num(other.range_num), depth_num(other.depth_num), isDeepCopy(true) {
        if (other.Data && other.isDeepCopy) {
            create(other.freq, other.source_num, other.range_num, other.depth_num, other.Data, true);
        } else {
            Data = nullptr; // 浅拷贝时不复制数据
        }
    }

    // 拷贝赋值运算符
    Field_output& operator=(const Field_output& other) {
        if (this != &other) { // 防止自赋值
            clear(); // 释放旧资源

            freq = other.freq;
            source_num = other.source_num;
            range_num = other.range_num;
            depth_num = other.depth_num;

            if (other.Data && other.isDeepCopy) {
                create(other.freq, other.source_num, other.range_num, other.depth_num, other.Data, true);
            } else {
                Data = nullptr; // 浅拷贝时不复制数据
            }
        }
        return *this;
    }

    // 析构函数
    ~Field_output() {
        clear(); // 确保释放资源
    }

    // 创建方法，支持深拷贝和浅拷贝
    void create(float freq, int source_num, int range_num, int depth_num, std::complex<float>* data, bool is_deep_copy = true) {
        // 设置新参数
        this->freq = freq;
        this->source_num = source_num;
        this->range_num = range_num;
        this->depth_num = depth_num;
        this->isDeepCopy = is_deep_copy;

        // 参数校验
        if (this->source_num <= 0 || this->range_num <= 0 || this->depth_num <= 0) {
            std::cerr << "Error: Invalid parameters for memory allocation." << std::endl;
            return;
        }

        // 释放旧内存
        clear();

        if (data != nullptr) {
            if (is_deep_copy) {
                // 动态分配内存并复制内容（深拷贝）
                try {
                    Data = new std::complex<float>[static_cast<size_t>(this->source_num) * this->range_num * this->depth_num];
                    std::memcpy(Data, data, sizeof(std::complex<float>) * this->source_num * this->range_num * this->depth_num);
                } catch (const std::bad_alloc& e) {
                    std::cerr << "Memory allocation failed: " << e.what() << std::endl;
                    Data = nullptr;
                }
            } else {
                // 浅拷贝：直接使用原对象的 Data 指针
                Data = data;
            }
        } else {
            // 初始化为空状态
            this->freq = 0.0f;
            this->source_num = 0;
            this->range_num = 0;
            this->depth_num = 0;
            Data = nullptr;
        }
    }

    // 清理方法
    void clear() {
        if (isDeepCopy && Data) {
            delete[] Data;
        }
        Data = nullptr;
    }

    // 打印信息（用于调试）
    void printInfo() const {
        std::cout << "freq: " << freq << ", source_num: " << source_num
                  << ", range_num: " << range_num << ", depth_num: " << depth_num
                  << ", Data: " << (Data ? "Allocated" : "Not Allocated")
                  << ", isDeepCopy: " << (isDeepCopy ? "true" : "false") << std::endl;
    }
};



#endif // PARAMS_H