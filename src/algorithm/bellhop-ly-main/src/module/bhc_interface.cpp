#include "bhc_interface.h"

#include "util.h"
#include "trace.h"
#include "input_Beam.hpp"
#include "input_boundary.hpp"
#include "input_SSP.hpp"
#include "input_Angles.hpp"
#include "input_Sz_Rz_RR.hpp"
#include "input_reflcoef.hpp"
#include "input_sbp.hpp"
#include "input_Freq.hpp"

#include "output_ray.hpp"
#include "output_field.hpp"
#include "output_arr.hpp"
#include "output_EigenRay.hpp"
#include "run.h"

// 定义实现类
class bhc_interface_PIMPL
{
public:
    input_Beam INPUT_BEAM;
    input_SSP INPUT_SSP;
    input_Boundary INPUT_BOUNDARY;
    input_Angles INPUT_ANGLES;
    input_Sz_Rz_RR INPUT_SZ_RZ_RR;
    input_reflcoef INPUT_REFLCOEF;
    input_sbp INPUT_SBP;
    input_Freq INPUT_FREQ;

    output_Ray OUTPUT_RAY;
    output_Field OUTPUT_FIELD;
    output_arr OUTPUT_ARR;
    output_Eigen OUTPUT_EIGEN;
    bhc_interface_PIMPL()
    {
    }
    ~bhc_interface_PIMPL()
    {
    }
};

// 默认构造函数定义，不接收线程池参数
bhc_interface::bhc_interface()
    : params(new parameters()),
      output(new bhc_output()),
      impl(std::make_unique<bhc_interface_PIMPL>()),
      threadPool(nullptr) // 没有传入线程池时设置为 nullptr
{
    this->init(); // 初始化
}

bhc_interface::bhc_interface(ThreadPool &pool)
    : params(new parameters()),
      output(new bhc_output()),
      impl(std::make_unique<bhc_interface_PIMPL>()),
      threadPool(&pool) // 初始化传入的线程池引用
{
    this->init(); // 初始化
}

bhc_interface::~bhc_interface()
{
    // 释放params的各个成员变量的内存
    delete params->freqinfo;
    delete params->Pos;
    delete params->Beam;
    delete params->SSP;
    delete params->Angles;
    delete params->Bdry;
    delete params->SBP;
    delete params;

    // 释放output的各个成员变量的内存
    this->impl->OUTPUT_FIELD.Finalize(*this->output);
    this->impl->OUTPUT_RAY.Finalize(*this->output);
    delete this->output;
}

void bhc_interface::init() // 初始化
{
    if (!params)
    {
        std::cerr << "Error: Failed to allocate memory for parameters" << std::endl;
        exit(1);
    }
    // 初始化params的各个成员变量
    params->freqinfo = new FreqInfo();
    params->Pos = new Position();
    params->Beam = new BeamStructure();
    params->SSP = new SSPStructure();
    params->Angles = new AnglesStructure();
    params->Bdry = new BdryType();
    params->SBP = new SrcBmPat();

    this->NumThreads = 1; // 默认线程数为1
    this->field_size = 0; // 场大小初始化为0

    this->workMem_Ray = nullptr;      // 初始化共享内存指针
    this->is_setup = false;           // 初始化是否设置参数标志位
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    // 参数初始化
    impl->INPUT_BEAM.Init(params);
    impl->INPUT_SSP.Init(params);
    impl->INPUT_BOUNDARY.Init(params);
    impl->INPUT_ANGLES.Init(params);
    impl->INPUT_SZ_RZ_RR.Init(params);
    impl->INPUT_REFLCOEF.Init(params);
    impl->INPUT_SBP.Init(params);
    impl->INPUT_FREQ.Init(params);

    // default params
    // 注意：INPUT_SZ_RZ_RR 必须在 INPUT_ANGLES 之前初始化，
    // 因为 EstimateNumAngles() 需要访问 params.Pos->Rr 和 params.Pos->NRr
    impl->INPUT_BEAM.Default(params);
    impl->INPUT_SZ_RZ_RR.Default(params);
    impl->INPUT_SSP.Default(params);
    impl->INPUT_BOUNDARY.Default(params);
    impl->INPUT_ANGLES.Default(params);
    impl->INPUT_REFLCOEF.Default(params);
    impl->INPUT_SBP.Default(params);
    impl->INPUT_FREQ.Default(params);

    // output初始化
    impl->OUTPUT_RAY.Init(output);
    impl->OUTPUT_FIELD.Init(output);
    impl->OUTPUT_ARR.Init(output);
}

// 配置
void bhc_interface::setup() // 设置参数
{
    input_setup(); // 设置输入参数(外界输入参数，因此每次计算时候都重新计算一次环境)
    if (!this->is_setup)
    {
        this->output_setup();  // 若未配置，则配置输出的内存
        this->is_setup = true; // 设置配置标志位
    }
}

// 输入配置
void bhc_interface::input_setup() // 设置输入参数
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    // 预处理
    impl->INPUT_BEAM.Preprocess(params);
    impl->INPUT_SSP.Preprocess(params);
    impl->INPUT_BOUNDARY.Preprocess(params);
    impl->INPUT_ANGLES.Preprocess(params);
    impl->INPUT_SZ_RZ_RR.Preprocess(params);
    impl->INPUT_REFLCOEF.Preprocess(params);
    impl->INPUT_SBP.Preprocess(params);
    impl->INPUT_FREQ.Preprocess(params);

    // 初始化声压共享内存区域
    this->field_size = (size_t)params.Pos->NSz * (size_t)params.Pos->NRz_per_range * (size_t)params.Pos->NRr;
}
// 输出配置
void bhc_interface::output_setup() // 设置输出参数
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    if (is_MODE_Ray(*params.Beam) || is_MODE_EigenRay(*params.Beam))
    {
        if (this->workMem_Ray != nullptr)
        {
            delete[] this->workMem_Ray;
            this->workMem_Ray = nullptr; // 将指针置为 nullptr 以避免悬挂指针
        }
        this->workMem_Ray = new Ray2DPoint[this->NumThreads * MaxN]; // 分配共享内存区域

        impl->OUTPUT_RAY.Preprocess(params, output);
    }
    else if (is_MODE_Coherent(*params.Beam) || is_MODE_Incoherent(*params.Beam) || is_MODE_SemiCoherent(*params.Beam))
    {

        impl->OUTPUT_FIELD.Preprocess(params, output);
    }
    else if (is_MODE_Arrivals(*params.Beam))
    {

        impl->OUTPUT_ARR.Preprocess(params, output);
    }

    this->totalTasks = GetNumJobs(params.Pos, params.Angles); // 获取任务量
    std::cout << "Total tasks: " << this->totalTasks << std::endl;
}

void bhc_interface::setNumThreads(int numThreads) // 设置线程数
{
    this->NumThreads = numThreads;
}
void bhc_interface::setThreadPool(ThreadPool &pool) // 设置线程池
{
    this->threadPool = &pool;
}
int bhc_interface::getNumThreads() const // 获取线程数
{
    return this->NumThreads;
}

void bhc_interface::run() // 运行
{
    this->setup();        // 配置
    this->clearResults(); // 清除结果

    auto &beam = this->getParams().Beam; // 获取参数的Beam
    if (is_MODE_Ray(*beam))
    {
        this->runRay(); // 计算声线
    }
    else if (is_MODE_Coherent(*beam) || is_MODE_Incoherent(*beam) || is_MODE_SemiCoherent(*beam))
    {
        this->runField(); // 计算相干
    }
    else if (is_MODE_Arrivals(*beam))
    {
        this->runArrivals(); // 计算到达点
    }
    else if (is_MODE_EigenRay(*beam))
    {
        this->runEigenRay(); // 计算特征声线
    }

    // std::cout<< "Bounce_count: "<<output->Bounce_Ray_Count<<std::endl; //输出反弹次数
}

void bhc_interface::clearResults() // 清除结果
{
    auto &output = this->getOutput(); // 获取输出
    auto &params = this->getParams(); // 获取参数

    this->impl->OUTPUT_FIELD.ClearResults(params, output);
    this->impl->OUTPUT_RAY.ClearResults(params, output);
    this->impl->OUTPUT_ARR.ClearResults(params, output);
    this->impl->OUTPUT_EIGEN.ClearResults(params, output);
}

void bhc_interface::runRay()
{
    // auto start = std::chrono::high_resolution_clock::now(); // 计时开始
    auto &paramsRef = this->getParams_const(); // 获取参数的常量引用
    auto &outputRef = this->getOutput();       // 获取输出的引用

    if (threadPool)
    { // 如果有线程池
        for (size_t threadId = 0; threadId < this->NumThreads; ++threadId)
        {
            // 把任务放入线程池中
            threadPool->enqueue([this, &paramsRef, &outputRef, threadId]
                                {
                Ray2DPoint* threadRayMemStart = this->workMem_Ray + threadId * MaxN; // 当前线程的独立内存区域

                // 当前线程处理的任务 ID 满足 taskID % NumThreads == threadId
                for (size_t taskID = threadId; taskID < this->totalTasks; taskID += this->NumThreads) {
                    RunRayWorker(std::ref(paramsRef), std::ref(outputRef), taskID, threadRayMemStart);
                } });
        }

        threadPool->wait_completion(); // 等待所有任务完成
    }
    else
    { // 如果没有线程池
        // 单线程模式：直接依次执行所有任务
        for (int i = 0; i < this->totalTasks; i++)
        {
            RunRayWorker(paramsRef, outputRef, i, this->workMem_Ray);
        }
    }

    // auto end = std::chrono::high_resolution_clock::now(); // 计时结束
    // auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count(); // 计算运行时间
    // std::cout << "Total time: " << duration << " milliseconds" << std::endl;
}

void bhc_interface::runArrivals() // 计算到达点
{
    // auto start = std::chrono::high_resolution_clock::now(); // 计时开始
    auto &paramsRef = this->getParams_const(); // 获取参数的常量引用
    auto &outputRef = this->getOutput();       // 获取输出的引用

    if (threadPool)
    { // 如果有线程池
        for (size_t threadId = 0; threadId < this->NumThreads; ++threadId)
        {
            // 把任务放入线程池中
            threadPool->enqueue([this, &paramsRef, &outputRef, threadId]
                                {
                    // 当前线程处理的任务 ID 满足 taskID % NumThreads == threadId
                    for (size_t taskID = threadId; taskID < this->totalTasks; taskID += this->NumThreads) {
                        FieldWorker(paramsRef, outputRef, taskID, outputRef.u_AllSources, outputRef.v_AllSources, outputRef.h_AllSources);
                    } });
        }

        threadPool->wait_completion(); // 等待所有任务完成
    }
    else
    { // 如果没有线程池
        // 单线程模式：直接依次执行所有任务
        for (int i = 0; i < this->totalTasks; i++)
        {
            FieldWorker(paramsRef, outputRef, i, outputRef.u_AllSources, outputRef.v_AllSources, outputRef.h_AllSources);
        }
    }
}

void bhc_interface::runField()
{
    // auto start = std::chrono::high_resolution_clock::now(); // 计时开始
    auto &paramsRef = this->getParams_const(); // 获取参数的常量引用
    auto &outputRef = this->getOutput();       // 获取输出的引用

    if (threadPool)
    { // 如果有线程池
        for (size_t threadId = 0; threadId < this->NumThreads; ++threadId)
        {
            // 把任务放入线程池中
            threadPool->enqueue([this, &paramsRef, &outputRef, threadId]
                                {
                // 当前线程处理的任务 ID 满足 taskID % NumThreads == threadId
                for (size_t taskID = threadId; taskID < this->totalTasks; taskID += this->NumThreads) {
                    FieldWorker(paramsRef, outputRef, taskID, outputRef.u_AllSources, outputRef.v_AllSources, outputRef.h_AllSources);
                } });
        }

        threadPool->wait_completion(); // 等待所有任务完成
    }
    else
    { // 如果没有线程池
        // 单线程模式：直接依次执行所有任务
        for (int i = 0; i < this->totalTasks; i++)
        {
            FieldWorker(paramsRef, outputRef, i, outputRef.u_AllSources, outputRef.v_AllSources, outputRef.h_AllSources);
        }
    }

    impl->OUTPUT_FIELD.PostProcessTL(paramsRef, outputRef);

    // auto end = std::chrono::high_resolution_clock::now(); // 计时结束
    // auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count(); // 计算运行时间
    // std::cout << "Total time: " << duration << " milliseconds" << std::endl;
}

void bhc_interface::runEigenRay() // 计算特征声线
{
}

void bhc_interface::set_Freq(double freq) // 设置频率
{
    auto &params = this->getParams();        // 获取参数
    impl->INPUT_FREQ.set_freq(params, freq); // 设置频率
}

void bhc_interface::set_freqvec(VectorXd freqvec) // 设置频率向量
{
    auto &params = this->getParams();              // 获取参数
    impl->INPUT_FREQ.set_freqvec(params, freqvec); // 设置频率向量
}

void bhc_interface::set_Angle(const VectorXd &angles_in)
{
    auto &params = this->getParams();                 // 获取参数
    impl->INPUT_ANGLES.set_angles(params, angles_in); // 设置角度
}

void bhc_interface::set_Angle(const double &start, const double &end, const int &Nalpha) // 设置角度范围（插值）
{
    auto &params = this->getParams();                          // 获取参数
    impl->INPUT_ANGLES.set_angles(params, start, end, Nalpha); // 设置角度
}

void bhc_interface::set_SSP_1D(SSP_1D &ssp) // 设置SSP
{
    auto &params = this->getParams();        // 获取参数
    impl->INPUT_SSP.set_SSP_1D(params, ssp); // 设置1D SSP
}

void bhc_interface::set_SSP_2D(SSP_2D &ssp) // 设置SSP（2D）
{
    auto &params = this->getParams();        // 获取参数
    impl->INPUT_SSP.set_SSP_2D(params, ssp); // 设置2D SSP
}

void bhc_interface::set_SSP_mode(SSP_Mode mode) // 设置SSP模式
{
    auto &params = this->getParams();           // 获取参数
    impl->INPUT_SSP.set_SSP_mode(params, mode); // 设置SSP模式
}

void bhc_interface::set_AttenUnit(Atten_Mode mode) // 设置密度
{
    auto &params = this->getParams();            // 获取参数
    impl->INPUT_SSP.set_AttenUnit(params, mode); // 设置密度
}

void bhc_interface::set_Sz(const VectorXd &Sz)
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    this->impl->OUTPUT_FIELD.Finalize(output);
    this->impl->OUTPUT_RAY.Finalize(output);
    this->is_setup = false;
    impl->INPUT_SZ_RZ_RR.set_Sz(params, Sz); // 设置 Sz
}

void bhc_interface::set_Sz(const double &start, const double &end, const int &NSz) // 设置声源深度（插值）
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    this->impl->OUTPUT_FIELD.Finalize(output);
    this->impl->OUTPUT_RAY.Finalize(output);
    this->is_setup = false;
    impl->INPUT_SZ_RZ_RR.set_Sz(params, start, end, NSz); // 设置 Sz
}

void bhc_interface::set_Rr(const VectorXd &Rr, bool is_km) // 设置水平接收
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    this->impl->OUTPUT_FIELD.Finalize(output);
    this->impl->OUTPUT_RAY.Finalize(output);
    this->is_setup = false;
    impl->INPUT_SZ_RZ_RR.set_Rr(params, Rr, is_km); // 设置 Rr
}

void bhc_interface::set_Rr(const double &start, const double &end, const int &NRr, bool is_km) // 设置水平接收（插值）
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    this->impl->OUTPUT_FIELD.Finalize(output);
    this->impl->OUTPUT_RAY.Finalize(output);
    this->is_setup = false;
    impl->INPUT_SZ_RZ_RR.set_Rr(params, start, end, NRr, is_km); // 设置 Rr
}

void bhc_interface::set_Rz(const VectorXd &Rz) // 设置垂直接收
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    this->impl->OUTPUT_FIELD.Finalize(output);
    this->impl->OUTPUT_RAY.Finalize(output);
    this->is_setup = false;
    impl->INPUT_SZ_RZ_RR.set_Rz(params, Rz); // 设置 Rz
}

void bhc_interface::set_Rz(const double &start, const double &end, const int &NRz) // 设置垂直接收（插值）
{
    auto &params = this->getParams(); // 获取参数
    auto &output = this->getOutput(); // 获取输出
    this->impl->OUTPUT_FIELD.Finalize(output);
    this->impl->OUTPUT_RAY.Finalize(output);
    this->is_setup = false;
    impl->INPUT_SZ_RZ_RR.set_Rz(params, start, end, NRz); // 设置 Rz
}

// 边界条件设置类
void bhc_interface::set_surface_Type(BC_Mode bc) // 设置边界条件类型
{
    auto &params = this->getParams();                  // 获取参数
    impl->INPUT_BOUNDARY.set_surface_Type(params, bc); // 设置边界条件类型
}

void bhc_interface::set_bottom_Type(BC_Mode bc) // 设置底部边界条件类型
{
    auto &params = this->getParams();                 // 获取参数
    impl->INPUT_BOUNDARY.set_bottom_Type(params, bc); // 设置底部边界条件类型
}

void bhc_interface::set_ATI(const std::vector<Vector2d> &atiPts, const bdryType_Mode &atiType) // 设置ATI
{
    auto &params = this->getParams();                     // 获取参数
    impl->INPUT_BOUNDARY.setATI(params, atiPts, atiType); // 设置ATI
}

void bhc_interface::set_ATI(const std::vector<Vector2d> &atiPts, const std::vector<HSInfo2> &atiHS, const bdryType_Mode &atiType)
{
    auto &params = this->getParams();                            // 获取参数
    impl->INPUT_BOUNDARY.setATI(params, atiPts, atiHS, atiType); // 设置ATI
}

void bhc_interface::set_BTY(const std::vector<Vector2d> &btyPts, const bdryType_Mode &btyType) // 设置BTY
{
    auto &params = this->getParams();                     // 获取参数
    impl->INPUT_BOUNDARY.setBTY(params, btyPts, btyType); // 设置BTY
}

void bhc_interface::set_BTY(const std::vector<Vector2d> &btyPts, const std::vector<HSInfo2> &btyHS, const bdryType_Mode &btyType)
{
    auto &params = this->getParams();                            // 获取参数
    impl->INPUT_BOUNDARY.setBTY(params, btyPts, btyHS, btyType); // 设置BTY
}

void bhc_interface::set_BottomLine(double zTemp, double alphaR, double alphaI, double betaR, double betaI, double rho) // 设置底部半空间
{
    auto &params = this->getParams();                                                     // 获取参数
    impl->INPUT_BOUNDARY.setBottomLine(params, zTemp, alphaR, alphaI, betaR, betaI, rho); // 设置底部半空间
}

void bhc_interface::set_SurfaceLine(double zTemp, double alphaR, double alphaI, double betaR, double betaI, double rho) // 设置表面半空间
{
    auto &params = this->getParams();                                                      // 获取参数
    impl->INPUT_BOUNDARY.setSurfaceLine(params, zTemp, alphaR, alphaI, betaR, betaI, rho); // 设置表面半空间
}

void bhc_interface::set_Surface_Grain(double zTemp, double Mz) // 设置表面粒子
{
    auto &params = this->getParams();                         // 获取参数
    impl->INPUT_BOUNDARY.setSurface_Grain(params, zTemp, Mz); // 设置表面粒子
}

void bhc_interface::set_Bottom_Grain(double zTemp, double Mz) // 设置底部粒子
{
    auto &params = this->getParams();                        // 获取参数
    impl->INPUT_BOUNDARY.setBottom_Grain(params, zTemp, Mz); // 设置底部粒子
}

// 波束选项
void bhc_interface::set_BeamType(Beam_Mode::Beam_Type type) // 射线类型
{
    auto &params = this->getParams();           // 获取参数
    impl->INPUT_BEAM.setBeamType(params, type); // 设置射线类型
}

void bhc_interface::set_BeamShiftType(Beam_Mode::Beam_Shift_Type type) // 设置位移类型
{
    auto &params = this->getParams();                // 获取参数
    impl->INPUT_BEAM.setBeamShiftType(params, type); // 设置位移类型
}

void bhc_interface::set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type type) // 设置曲率类型
{
    auto &params = this->getParams();                    // 获取参数
    impl->INPUT_BEAM.setBeamCurvatureType(params, type); // 设置曲率类型
}

void bhc_interface::set_BeamWidthType(Beam_Mode::Beam_Width_Type type) // 设置波束宽度类型
{
    auto &params = this->getParams();                // 获取参数
    impl->INPUT_BEAM.setBeamWidthType(params, type); // 设置波束宽度类型
}

void bhc_interface::set_GridType(Grid_Mode type) // 设置网格类型
{
    auto &params = this->getParams();           // 获取参数
    impl->INPUT_BEAM.setGridType(params, type); // 设置网格类型
}

void bhc_interface::set_Box(float r, float z) // 设置传播范围
{
    auto &params = this->getParams();      // 获取参数
    impl->INPUT_BEAM.setBox(params, r, z); // 设置传播范围
}

void bhc_interface::set_Deltas(float deltas) // 设置网格步长
{
    auto &params = this->getParams();           // 获取参数
    impl->INPUT_BEAM.setDeltas(params, deltas); // 设置网格步长
}

void bhc_interface::set_SourceType(Source_Mode type) // 设置源类型
{
    auto &params = this->getParams();             // 获取参数
    impl->INPUT_BEAM.setSourceType(params, type); // 设置源类型
}

void bhc_interface::set_RunMode(Run_Mode mode) // 运行模式
{
    auto &params = this->getParams();          // 获取参数
    impl->INPUT_BEAM.setRunMode(params, mode); // 设置运行模式
}

void bhc_interface::set_Velocity_enable(bool is_Velocity) // 设置是否计算振速
{
    auto &params = this->getParams(); // 获取参数
    params.is_Velocity = is_Velocity; // 设置是否计算振速
}
void bhc_interface::set_outpres_enable(bool is_outpres) // 设置是否计算振速
{
    auto &params = this->getParams(); // 获取参数
    params.is_Velocity = is_outpres; // 设置是否计算振速
}

// void setNimage_iBeamWindow_Component(int Nimage, int iBeamWindow, char Component);//设置图像数目和窗口大小
// void setEpsMultiplier_rLoop(float epsMultiplier, float rLoop);

// 反射系数
void bhc_interface::set_ReflCoef_Top(std::vector<ReflectionCoef> ReflCoef) // 设置顶部反射系数
{
    auto &params = this->getParams();                        // 获取参数
    impl->INPUT_REFLCOEF.set_ReflCoef_Top(params, ReflCoef); // 设置顶部反射系数
}
void bhc_interface::set_ReflCoef_Bottom(std::vector<ReflectionCoef> ReflCoef) // 设置底部反射系数
{
    auto &params = this->getParams();                        // 获取参数
    impl->INPUT_REFLCOEF.set_ReflCoef_Bot(params, ReflCoef); // 设置底部反射系数
}

// 指向性
void bhc_interface::set_SBP(const VectorXd &pat, const VectorXd &theta) // 设置指向性
{
    auto &params = this->getParams();            // 获取参数
    impl->INPUT_SBP.set_Pat(params, pat, theta); // 设置指向性
}

// get
VectorXd bhc_interface::get_Angles()
{
    return impl->INPUT_ANGLES.get_angles(this->getParams_const());
}
BeamStructure bhc_interface::get_BeamStructure()
{
    return impl->INPUT_BEAM.get_BeamStructure(this->getParams_const());
}
std::vector<Vector2d> bhc_interface::get_ATI()
{
    return impl->INPUT_BOUNDARY.get_ATI(this->getParams_const());
}
std::vector<Vector2d> bhc_interface::get_BTY()
{
    return impl->INPUT_BOUNDARY.get_BTY(this->getParams_const());
}
VectorXd bhc_interface::get_BottomLine()
{
    return impl->INPUT_BOUNDARY.get_BottomLine(this->getParams_const());
}
VectorXd bhc_interface::get_SurfaceLine()
{
    return impl->INPUT_BOUNDARY.get_SurfaceLine(this->getParams_const());
}
double bhc_interface::get_freq()
{
    return impl->INPUT_FREQ.get_freq(this->getParams_const());
}
std::vector<ReflectionCoef> bhc_interface::get_ReflCoef_Top()
{
    return impl->INPUT_REFLCOEF.get_ReflCoef_Top(this->getParams_const());
}
std::vector<ReflectionCoef> bhc_interface::get_ReflCoef_Bottom()
{
    return impl->INPUT_REFLCOEF.get_ReflCoef_Bot(this->getParams_const());
}
std::pair<VectorXd, VectorXd> bhc_interface::get_SBP()
{
    return impl->INPUT_SBP.get_SBP(this->getParams_const());
}
SSP_1D bhc_interface::get_SSP_1D()
{
    return impl->INPUT_SSP.get_SSP_1D(this->getParams_const());
}
SSP_2D bhc_interface::get_SSP_2D()
{
    return impl->INPUT_SSP.get_SSP_2D(this->getParams_const());
}
VectorXd bhc_interface::get_Sz()
{
    return impl->INPUT_SZ_RZ_RR.get_Sz(this->getParams_const());
}
VectorXd bhc_interface::get_Rr()
{
    return impl->INPUT_SZ_RZ_RR.get_Rr(this->getParams_const());
}
VectorXd bhc_interface::get_Rz()
{
    return impl->INPUT_SZ_RZ_RR.get_Rz(this->getParams_const());
}

Field_output bhc_interface::get_U(int srcIndex, bool is_deep_copy) // 获取某个声源复声压
{
    auto &input = this->getParams_const();  // 获取输入
    auto &output = this->getOutput_const(); // 获取输出
    if ((srcIndex < 0) || srcIndex >= input.Pos->NSz)
    {
        std::cerr << "Error: srcIndex out of range" << std::endl;
    }
    Field_output result;
    result.create(input.freqinfo->freq, 1, input.Pos->NRr, input.Pos->NRz_per_range,
                  output.u_AllSources + srcIndex * input.Pos->NRr * input.Pos->NRz_per_range,
                  is_deep_copy);

    return result;
}

Field_output bhc_interface::get_V(int srcIndex, bool is_deep_copy) // 获取某个声源复垂直振速
{

    auto &input = this->getParams_const();  // 获取输入
    auto &output = this->getOutput_const(); // 获取输出
    if ((srcIndex < 0) || srcIndex >= input.Pos->NSz)
    {
        std::cerr << "Error: srcIndex out of range" << std::endl;
    }
    Field_output result;
    result.create(input.freqinfo->freq, 1, input.Pos->NRr, input.Pos->NRz_per_range,
                  output.v_AllSources + srcIndex * input.Pos->NRr * input.Pos->NRz_per_range,
                  is_deep_copy);

    return result;
}

Field_output bhc_interface::get_H(int srcIndex, bool is_deep_copy) // 获取某个声源水平振速
{
    auto &input = this->getParams_const();  // 获取输入
    auto &output = this->getOutput_const(); // 获取输出
    if ((srcIndex < 0) || srcIndex >= input.Pos->NSz)
    {
        std::cerr << "Error: srcIndex out of range" << std::endl;
    }
    Field_output result;
    result.create(input.freqinfo->freq, 1, input.Pos->NRr, input.Pos->NRz_per_range,
                  output.h_AllSources + srcIndex * input.Pos->NRr * input.Pos->NRz_per_range,
                  is_deep_copy); // 创建结果

    return result;
}
Field_output bhc_interface::get_U_AllSources(bool is_deep_copy) // 获取全部声源的复声压
{
    auto &input = this->getParams_const();  // 获取输入
    auto &output = this->getOutput_const(); // 获取输出
    Field_output result;
    result.create(input.freqinfo->freq, input.Pos->NSz, input.Pos->NRr, input.Pos->NRz_per_range,
                  output.u_AllSources,
                  is_deep_copy);

    return result;
}
Field_output bhc_interface::get_V_AllSources(bool is_deep_copy) // 获取全部声源的垂直振速
{
    auto &input = this->getParams_const();  // 获取输入
    auto &output = this->getOutput_const(); // 获取输出
    Field_output result;
    result.create(input.freqinfo->freq, input.Pos->NSz, input.Pos->NRr, input.Pos->NRz_per_range,
                  output.v_AllSources,
                  is_deep_copy);

    return result;
}

Field_output bhc_interface::get_H_AllSources(bool is_deep_copy) // 获取全部声源的水平振速
{
    auto &input = this->getParams_const();  // 获取输入
    auto &output = this->getOutput_const(); // 获取输出
    Field_output result;
    result.create(input.freqinfo->freq, input.Pos->NSz, input.Pos->NRr, input.Pos->NRz_per_range,
                  output.h_AllSources,
                  is_deep_copy);

    return result;
}

std::complex<float> *bhc_interface::get_u(int srcIndex) // 获取某个声源复声压指针
{
    auto &output = this->getOutput_const(); // 获取输出
    auto &input = this->getParams_const();  // 获取输入
    return output.u_AllSources + srcIndex * input.Pos->NRr * input.Pos->NRz_per_range;
}

std::complex<float> *bhc_interface::get_v(int srcIndex) // 获取某个声源复垂直振速
{
    auto &output = this->getOutput_const(); // 获取输出
    auto &input = this->getParams_const();  // 获取输入
    return output.v_AllSources + srcIndex * input.Pos->NRr * input.Pos->NRz_per_range;
}
std::complex<float> *bhc_interface::get_h(int srcIndex) // 获取某个声源水平振速
{
    auto &output = this->getOutput_const(); // 获取输出
    auto &input = this->getParams_const();  // 获取输入
    return output.h_AllSources + srcIndex * input.Pos->NRr * input.Pos->NRz_per_range;
}
std::complex<float> *bhc_interface::get_u_AllSources() // 获取全部声源的复声压
{
    auto &output = this->getOutput_const(); // 获取输出
    return output.u_AllSources;
}
std::complex<float> *bhc_interface::get_v_AllSources() // 获取全部声源的垂直振速
{
    auto &output = this->getOutput_const(); // 获取输出
    return output.v_AllSources;
}
std::complex<float> *bhc_interface::get_h_AllSources() // 获取全部声源的水平振速
{
    auto &output = this->getOutput_const(); // 获取输出
    return output.h_AllSources;
}

RayInfo bhc_interface::get_RayInfo() // 获取射线信息
{
    auto &output = this->getOutput_const(); // 获取输出
    RayInfo result(output.rayInfo);         // 拷贝结果
    return result;
}
ArrInfo bhc_interface::get_Arrivals() // 获取某个声源的到达点信息
{
    auto &output = this->getOutput_const(); // 获取输出
    return output.arrInfo;
}

// 输出

void bhc_interface::export_result(std::string filename) // 导出结果到文件
{
    auto &input = this->getParams_const(); // 获取输入
    auto &beam = input.Beam;               // 获取射线参数
    if (is_MODE_Arrivals(*beam))
    {
        std::string filename_arr = filename + ".arr";
        this->export_Arrivals(filename_arr); // 导出到文件
    }
    else if (is_MODE_Coherent(*beam) || is_MODE_Incoherent(*beam) || is_MODE_SemiCoherent(*beam))
    {
        // this->export_Pressure(filename);  // 导出声压场数据 
        // this->export_Pressure2shd(filename);// 导出shd文件
        if(input.is_outpres){  
           this->export_Pressure(filename);  // 导出声压场数据
        }
        else{
            this->export_tlt(filename);     // 导出传播损失
        }
        if (input.is_Velocity)
        {
            std::string filename_V = filename + "_V.bin";
            std::string filename_H = filename + "_H.bin";
            this->export_Horizontal_Velocity(filename_H); // 导出水平振速
            this->export_Vertical_Velocity(filename_V);   // 导出垂直振速
        }
    }
    else if (is_MODE_Ray(*beam))
    {
        this->export_ray(filename); // 导出声线数据
    }
    else if (is_MODE_EigenRay(*beam))
    {
        std::string filename_eigenray = filename + "_eigenray.txt";
        this->export_eigenray(filename_eigenray);
    }
}

//声明传播损失输出数据
void bhc_interface::export_tlt(std::string filename) // 导出声压场数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    std::string filename_tlt = filename + "_tlt.txt";
    // 打开文件进行二进制写入
    std::ofstream file(filename_tlt);

    if (!file.is_open())
    {
        // 处理文件打开失败的情况
        std::cerr << "无法打开文件: " << filename_tlt << std::endl;
        return;
    }

    // 遍历所有位置并写入声压值的实部和虚部
    for (int isz = 0; isz < input.Pos->NSz; ++isz)
    {
        for (int irz = 0; irz < input.Pos->NRz_per_range; ++irz)
        {
            for (int ir = 0; ir < input.Pos->NRr; ++ir)
            {
                std::complex<float> &P = output.u_AllSources[GetFieldAddr(isz, irz, ir, input.Pos)];
                // 计算传播损失
                float pressureMag = std::abs(P);  //对复数取绝对值
                float TL;
                if (std::isnan(pressureMag) || std::isinf(pressureMag)) {
                TL = 1e-6;                   // 判断如果存在nan或者inf则改为1e-6
            }
            if(pressureMag < 1e-7){
               TL=1e-7;                    // 判断小于1e-37，则等于1e-37
            }
            else {
              TL = pressureMag;         
            }

            float tlt = -20.0 * log10(TL); //-20lg计算TL 
            file << tlt;
            if (ir < input.Pos->NRr - 1)
            file << ",";
            }
            file << "\n";
        }
    }
    file.close();
}
void bhc_interface::export_eigenray(std::string filename) //导出本征声线
{
    // const auto &arrinfo = this->getOutput_const().arrInfo; // 获取输出
    // const auto &input = this->getParams_const();           // 获取输入
    // const auto &pos = input.Pos;                           // 获取位置信息
    // std::ofstream AARRFile(filename);
    // if (!AARRFile.is_open())
    // {
    //     std::cerr << "Error: Failed to open file " << filename << std::endl;
    //     exit(1);
    // }

    // // 设置输出格式：宽度为10，右对齐
    // AARRFile << std::fixed << std::setprecision(6) << std::right; // 设置浮点数精度和对齐方式
    // int width = 15;                                               // 设置统一宽度

    // // 写入头
    // AARRFile << std::setw(width) << "'2D'" << '\n';
    // AARRFile << std::setw(width) << input.freqinfo->freq << '\n';
    // AARRFile << std::setw(width) << pos->NSz;
    // for (int i = 0; i < pos->NSz; i++)
    // {
    //     AARRFile << std::setw(width) << pos->Sz[i];
    // }
    // AARRFile << '\n';
    // AARRFile << std::setw(width) << pos->NRz;
    // for (int i = 0; i < pos->NRz; i++)
    // {
    //     AARRFile << std::setw(width) << pos->Rz[i];
    // }
    // AARRFile << '\n';
    // AARRFile << std::setw(width) << pos->NRr;
    // for (int i = 0; i < pos->NRr; i++)
    // {
    //     AARRFile << std::setw(width) << pos->Rr[i];
    // }
    // AARRFile << '\n';

    // // 遍历所有位置
    // for (int32_t isz = 0; isz < pos->NSz; ++isz)
    // {
    //     for (int32_t iz = 0; iz < pos->NRz_per_range; ++iz)
    //     {
    //         for (int32_t ir = 0; ir < pos->NRr; ++ir)
    //         {
    //             size_t base = GetFieldAddr(isz, iz, ir, pos);

    //             int32_t narr = arrinfo.NArr[base];
    //             AARRFile << std::setw(width) << narr << '\n';

    //             for (int32_t iArr = 0; iArr < narr; ++iArr)
    //             {
    //                 Arrival *arr = &arrinfo.Arr[base * arrinfo.MaxNArr + iArr];

    //                 AARRFile << std::setw(width) << arr->A << "\t";
    //                 AARRFile << std::setw(width) << fmod((float)RadDeg * arr->Phase, 360.0f) << "\t"; //% 转换为角度区间[0,360]
    //                 AARRFile << std::setw(width) << arr->delay.real() << "\t"
    //                          << std::setw(width) << arr->delay.imag() << "\t";
    //                 AARRFile << std::setw(width) << arr->SrcDeclAngle << "\t";
    //                 AARRFile << std::setw(width) << arr->RcvrDeclAngle << "\t";
    //                 AARRFile << std::setw(width) << arr->NTopBnc << "\t"
    //                          << std::setw(width) << arr->NBotBnc << '\n';
    //             }
    //         }
    //     }
    // }
    // auto &output = this->getOutput(); // 获取输出
    // auto &input = this->getParams();  // 获取输入
    // // 导出声线数据
    // std::ofstream file(filename);
    // if (!file.is_open())
    // {
    //     std::cerr << "Error: Failed to open file " << filename << std::endl;
    //     exit(1);
    // }
    // for (int i = 0; i < output.rayInfo.NRays; i++)
    // {
    //     auto &ray = output.rayInfo.rayResult[i];
    //     if(ray.Ray[ray.Nsteps - 1].NumTopBnc == 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc <= 1){
    //         for (int j = 0; j < ray.Nsteps; j++)
    //         {
    //             const auto &point = ray.Ray[j];
    //             file << std::fixed << std::setprecision(10)
    //                 << point.x(0)<< "," << point.x(1) << std::endl;
    //         }
    //         file << '\n';
    //     }
    // }
}
void bhc_interface::export_ray(std::string filename) // 导出声线数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 导出声线数据
    std::string filename_raycolor = filename + "_raycolor.txt";
    std::string filename_ray = filename + "_ray.txt";
    std::ofstream file_raycolor(filename_raycolor);
    std::ofstream file_ray(filename_ray);
    if (!file_ray.is_open() || ! file_raycolor.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename << std::endl;
        exit(1);
    }
    for (int i = 0; i < output.rayInfo.NRays; i++)
    {
        auto &ray = output.rayInfo.rayResult[i];
        // 直达声声线
        if(ray.Ray[ray.Nsteps - 1].NumTopBnc == 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc == 0){
            for (int j = 0; j < ray.Nsteps; j++)
            {
                const auto &point = ray.Ray[j];
                file_ray << std::fixed << std::setprecision(10)
                    << point.x(0)<< "," << point.x(1) << std::endl;
            }
            file_raycolor << '+' << output.rayInfo.NRays << '\n';
            file_raycolor << ';' << i << '\n';
            file_raycolor << 0 << '\n';
            file_ray << '\n';
        }
        // 海底反射声线
        if(ray.Ray[ray.Nsteps - 1].NumTopBnc > 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc == 0){
            for (int j = 0; j < ray.Nsteps; j++)
            {
                const auto &point = ray.Ray[j];
                file_ray << std::fixed << std::setprecision(10)
                    << point.x(0)<< "," << point.x(1) << std::endl;
            }
            file_ray << '\n';
            file_raycolor << '+' << output.rayInfo.NRays << '\n';
            file_raycolor << ';' << i << '\n';
            file_raycolor << 1 << '\n';
        }
           // 海面反射声线
        if(ray.Ray[ray.Nsteps - 1].NumTopBnc == 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc > 0){
            for (int j = 0; j < ray.Nsteps; j++)
            {
                const auto &point = ray.Ray[j];
                file_ray << std::fixed << std::setprecision(10)
                    << point.x(0)<< "," << point.x(1) << std::endl;
            }
            file_ray << '\n';
            file_raycolor << '+' << output.rayInfo.NRays << '\n';
            file_raycolor << ';' << i << '\n';
            file_raycolor << 2 << '\n';
        }
            // 海底海面反射声线
        if(ray.Ray[ray.Nsteps - 1].NumTopBnc > 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc > 0){
            for (int j = 0; j < ray.Nsteps; j++)
            {
                const auto &point = ray.Ray[j];
                file_ray << std::fixed << std::setprecision(10)
                    << point.x(0)<< "," << point.x(1) << std::endl;
            }
            file_ray << '\n';
            file_raycolor << '+' << output.rayInfo.NRays << '\n';
            file_raycolor << ';' << i << '\n';
            file_raycolor << 3 << '\n';
        }
    }
    file_ray.close();
    file_raycolor.close();
}
void bhc_interface::export_Pressure(std::string filename) // 导出声压场数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    std::string filename_PRE = filename + "_PRe.txt";
    std::string filename_PIM = filename + "_PIM.txt";
    // 打开文件
    std::ofstream file_re(filename_PRE);
    std::ofstream file_im(filename_PIM);
    if (!file_re.is_open()|| !file_im.is_open())
    {
        // 处理文件打开失败的情况
        std::cerr << "无法打开文件: " << filename << std::endl;
        return;
    }
    // 遍历所有位置并写入声压值的实部和虚部
    for (int isz = 0; isz < input.Pos->NSz; ++isz)
    {
        for (int irz = 0; irz < input.Pos->NRz_per_range; ++irz)
        {
            for (int ir = 0; ir < input.Pos->NRr; ++ir)
            {
                std::complex<float> &P = output.u_AllSources[GetFieldAddr(isz, irz, ir, input.Pos)];
                // 写入声压值的实部和虚部
                float realPart = P.real();
                float imagPart = P.imag();
                file_re << realPart << ',';
                file_im << imagPart << ',';
            }
            file_re << '\n';
            file_im << '\n';
        }
    }
    file_re.close();
    file_im.close();
}
void bhc_interface::export_Pressure2shd(std::string filename)
{
    int LRecl;
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 打开文件
    std::ofstream SHDFile = std::ofstream(filename + ".shd", std::ios::binary);
    float Atten = 0.0;

    int Ntheta = 1, NSx = 1, NSy = 1, Nfreq = 1;
    std::vector<double> freqvec(Nfreq, input.freqinfo->freq);
    std::vector<float> theta(Ntheta, 0.0), Sx(NSx, 0.0), Sy(NSy, 0.0);
    std::vector<float> Sz(input.Pos->NSz);
    for (int i = 0; i < input.Pos->NSz; i++)
    {
        Sz[i] = input.Pos->Sz[i];
    }
    std::vector<float> Rz(input.Pos->NRz);
    for (int i = 0; i < input.Pos->NRz; i++)
    {
        Rz[i] = input.Pos->Rz[i];
    }
    std::vector<float> Rr(input.Pos->NRr);
    for (int i = 0; i < input.Pos->NRr; i++)
    {
        Rr[i] = input.Pos->Rr[i];
    }

    std::string plottype;
    switch(input.Beam->GridType)
    {
        case Grid_Mode::MODE_I_Irregular :
            plottype = "irregular ";
            break;
        case Grid_Mode::MODE_R_Rectangular :
            plottype = "rectilin  ";
            break;
    }

    LRecl = std::max(std::max(std::max(std::max(std::max(41, 2 * input.freqinfo->Nfreq), Ntheta), input.Pos->NSz), input.Pos->NRz), 2 * input.Pos->NRr);

    SHDFile.write(reinterpret_cast<char *>(&LRecl), sizeof(int));
    SHDFile.write(input.Title.c_str(), input.Title.size());
    SHDFile.seekp(1 * 4 * LRecl, std::ios::beg);
    SHDFile.write(plottype.c_str(), 80);
    SHDFile.seekp(2 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(&Nfreq), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&Ntheta), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&NSx), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&NSy), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&input.Pos->NSz), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&input.Pos->NRz), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&input.Pos->NRr), sizeof(int));
    SHDFile.write(reinterpret_cast<char *>(&input.freqinfo->freq), sizeof(float));
    SHDFile.write(reinterpret_cast<char *>(&Atten), sizeof(float));
    SHDFile.seekp(3 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(freqvec.data()), Nfreq * sizeof(double));
    SHDFile.seekp(4 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(theta.data()), Ntheta * sizeof(float));
    SHDFile.seekp(5 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(Sx.data()), input.Pos->NSx * sizeof(float));
    SHDFile.seekp(6 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(Sy.data()), input.Pos->NSy * sizeof(float));
    SHDFile.seekp(7 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(Sz.data()), input.Pos->NSz * sizeof(float));
    SHDFile.seekp(8 * 4 * LRecl, std::ios::beg);
    SHDFile.write((char *)Rz.data(), Rz.size() * sizeof(float));
    SHDFile.seekp(9 * 4 * LRecl, std::ios::beg);
    SHDFile.write(reinterpret_cast<char *>(Rr.data()), Rr.size() * sizeof(float));

    // 遍历所有位置并写入声压值的实部和虚部
    for (int isz = 0; isz < input.Pos->NSz; ++isz)
    {
        for (int irz = 0; irz < input.Pos->NRz_per_range; ++irz)
        {
            int recnum = 10 + isz * input.Pos->NRz_per_range + irz;
            SHDFile.seekp(recnum * 4 * LRecl, std::ios::beg);
            for (int ir = 0; ir < input.Pos->NRr; ++ir)
            {
                std::complex<float> &P = output.u_AllSources[GetFieldAddr(isz, irz, ir, input.Pos)];

                // 写入声压值的实部和虚部
                float realPart = P.real();
                float imagPart = P.imag();

                SHDFile.write(reinterpret_cast<const char *>(&realPart), sizeof(float));
                SHDFile.write(reinterpret_cast<const char *>(&imagPart), sizeof(float));
            }
        }
    }

    SHDFile.close();
}
void bhc_interface::export_Horizontal_Velocity(std::string filename) // 导出水平振速
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入

    if (!input.is_Velocity)
    {
        std::cerr << "Error: 没有计算振速，无法导出水平振速" << std::endl;
        return;
    }

    // 打开文件进行二进制写入
    std::ofstream file(filename, std::ios::binary);

    if (!file.is_open())
    {
        // 处理文件打开失败的情况
        std::cerr << "无法打开文件: " << filename << std::endl;
        return;
    }

    // 写入频率信息和其他维度信息
    file.write(reinterpret_cast<const char *>(&input.freqinfo->freq), sizeof(double));
    file.write(reinterpret_cast<const char *>(&input.Pos->NSz), sizeof(int));
    file.write(reinterpret_cast<const char *>(&input.Pos->NRz_per_range), sizeof(int)); // 修正重复写入NRr的问题
    file.write(reinterpret_cast<const char *>(&input.Pos->NRr), sizeof(int));

    // 写入Sz序列
    int Sz_size = input.Pos->Sz.size();
    file.write(reinterpret_cast<const char *>(&Sz_size), sizeof(int)); // 先写入序列长度
/*     for (const auto &val : input.Pos->Sz)
    {
        file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
    } */
    for(int i = 0; i < Sz_size;++i){
     double val = input.Pos->Sz(i);
     file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
   }

    // 写入Rr序列
    int Rr_size = input.Pos->Rr.size();
    file.write(reinterpret_cast<const char *>(&Rr_size), sizeof(int)); // 先写入序列长度
/*     for (const auto &val : input.Pos->Rr)
    {
        file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
    } */
   for(int i = 0; i < Rr_size;++i){
     double val = input.Pos->Rr(i);
     file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
   }
    // 写入Rz序列
    int Rz_size = input.Pos->Rz.size();
    file.write(reinterpret_cast<const char *>(&Rz_size), sizeof(int)); // 先写入序列长度
/*     for (const auto &val : input.Pos->Rz)
    {
        file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
    } */
   for(int i = 0; i < Rz_size;++i){
     double val = input.Pos->Rz(i);
     file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
   }

    // 遍历所有位置并写入声压值的实部和虚部
    for (int isz = 0; isz < input.Pos->NSz; ++isz)
    {
        for (int irz = 0; irz < input.Pos->NRz_per_range; ++irz)
        {
            for (int ir = 0; ir < input.Pos->NRr; ++ir)
            {
                std::complex<float> &P = output.h_AllSources[GetFieldAddr(isz, irz, ir, input.Pos)];

                // 写入声压值的实部和虚部
                float realPart = P.real();
                float imagPart = P.imag();

                file.write(reinterpret_cast<const char *>(&realPart), sizeof(float));
                file.write(reinterpret_cast<const char *>(&imagPart), sizeof(float));
            }
        }
    }

    file.close();
}
void bhc_interface::export_Vertical_Velocity(std::string filename)
{                                     // 导出垂直振速
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入

    if (!input.is_Velocity)
    {
        std::cerr << "Error: 没有计算振速，无法导出垂直振速" << std::endl;
        return;
    }
    // 打开文件进行二进制写入
    std::ofstream file(filename, std::ios::binary);

    if (!file.is_open())
    {
        // 处理文件打开失败的情况
        std::cerr << "无法打开文件: " << filename << std::endl;
        return;
    }

    // 写入频率信息和其他维度信息
    file.write(reinterpret_cast<const char *>(&input.freqinfo->freq), sizeof(double));
    file.write(reinterpret_cast<const char *>(&input.Pos->NSz), sizeof(int));
    file.write(reinterpret_cast<const char *>(&input.Pos->NRz_per_range), sizeof(int)); // 修正重复写入NRr的问题
    file.write(reinterpret_cast<const char *>(&input.Pos->NRr), sizeof(int));

    // 写入Sz序列
    int Sz_size = input.Pos->Sz.size();
    file.write(reinterpret_cast<const char *>(&Sz_size), sizeof(int)); // 先写入序列长度
/*     for (const auto &val : input.Pos->Sz)
    {
        file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
    } */
   for(int i = 0; i < Sz_size;++i){
     double val = input.Pos->Sz(i);
     file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
   }

    // 写入Rr序列
    int Rr_size = input.Pos->Rr.size();
    file.write(reinterpret_cast<const char *>(&Rr_size), sizeof(int)); // 先写入序列长度
/*     for (const auto &val : input.Pos->Rr)
    {
        file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
    } */
   for(int i = 0; i < Rr_size;++i){
     double val = input.Pos->Rr(i);
     file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
   }

    // 写入Rz序列
    int Rz_size = input.Pos->Rz.size();
    file.write(reinterpret_cast<const char *>(&Rz_size), sizeof(int)); // 先写入序列长度
/*     for (const auto &val : input.Pos->Rz)
    {
        file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
    } */
   for(int i = 0; i < Rz_size;++i){
     double val = input.Pos->Rz(i);
     file.write(reinterpret_cast<const char *>(&val), sizeof(double)); // 使用sizeof(double)
   }

    // 遍历所有位置并写入声压值的实部和虚部
    for (int isz = 0; isz < input.Pos->NSz; ++isz)
    {
        for (int irz = 0; irz < input.Pos->NRz_per_range; ++irz)
        {
            for (int ir = 0; ir < input.Pos->NRr; ++ir)
            {
                std::complex<float> P = output.v_AllSources[GetFieldAddr(isz, irz, ir, input.Pos)];

                // 写入声压值的实部和虚部
                float realPart = P.real();
                float imagPart = P.imag();

                file.write(reinterpret_cast<const char *>(&realPart), sizeof(float));
                file.write(reinterpret_cast<const char *>(&imagPart), sizeof(float));
            }
        }
    }

    file.close();
}
void bhc_interface::export_Arrivals(std::string filename) // 导出到达点数据
{
    const auto &arrinfo = this->getOutput_const().arrInfo; // 获取输出
    const auto &input = this->getParams_const();           // 获取输入
    const auto &pos = input.Pos;                           // 获取位置信息
    std::ofstream AARRFile(filename);
    if (!AARRFile.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename << std::endl;
        exit(1);
    }

    // 设置输出格式：宽度为10，右对齐
    AARRFile << std::fixed << std::setprecision(6) << std::right; // 设置浮点数精度和对齐方式
    int width = 15;                                               // 设置统一宽度

    // 写入头
    AARRFile << std::setw(width) << "'2D'" << '\n';
    AARRFile << std::setw(width) << input.freqinfo->freq << '\n';
    AARRFile << std::setw(width) << pos->NSz;
    for (int i = 0; i < pos->NSz; i++)
    {
        AARRFile << std::setw(width) << pos->Sz[i];
    }
    AARRFile << '\n';
    AARRFile << std::setw(width) << pos->NRz;
    for (int i = 0; i < pos->NRz; i++)
    {
        AARRFile << std::setw(width) << pos->Rz[i];
    }
    AARRFile << '\n';
    AARRFile << std::setw(width) << pos->NRr;
    for (int i = 0; i < pos->NRr; i++)
    {
        AARRFile << std::setw(width) << pos->Rr[i];
    }
    AARRFile << '\n';

    // 遍历所有位置
    for (int32_t isz = 0; isz < pos->NSz; ++isz)
    {
        for (int32_t iz = 0; iz < pos->NRz_per_range; ++iz)
        {
            for (int32_t ir = 0; ir < pos->NRr; ++ir)
            {
                size_t base = GetFieldAddr(isz, iz, ir, pos);

                int32_t narr = arrinfo.NArr[base];
                AARRFile << std::setw(width) << narr << '\n';

                for (int32_t iArr = 0; iArr < narr; ++iArr)
                {
                    Arrival *arr = &arrinfo.Arr[base * arrinfo.MaxNArr + iArr];

                    AARRFile << std::setw(width) << arr->A << "\t";
                    AARRFile << std::setw(width) << fmod((float)RadDeg * arr->Phase, 360.0f) << "\t"; //% 转换为角度区间[0,360]
                    AARRFile << std::setw(width) << arr->delay.real() << "\t"
                             << std::setw(width) << arr->delay.imag() << "\t";
                    AARRFile << std::setw(width) << arr->SrcDeclAngle << "\t";
                    AARRFile << std::setw(width) << arr->RcvrDeclAngle << "\t";
                    AARRFile << std::setw(width) << arr->NTopBnc << "\t"
                             << std::setw(width) << arr->NBotBnc << '\n';
                }
            }
        }
    }
}
parameters &bhc_interface::getParams() const
{
    return *params;
} // 获取参数

parameters bhc_interface::getParams_Copy() const // 获取参数的副本
{
    return *params;
}

const parameters &bhc_interface::getParams_const() const
{
    return *params;
} // 获取参数

bhc_output &bhc_interface::getOutput() const
{
    return *output;
} // 获取输出
bhc_output bhc_interface::getOutput_Copy() const // 获取输出的副本
{
    return *output;
}

const bhc_output &bhc_interface::getOutput_const() const
{
    return *output;
} // 获取输出

void bhc_interface::from_json(const std::string &jsonPath) // 从json读取参数
{
    // 按照setXX来定义json
    std::ifstream file(jsonPath); // 打开文件流
    bhc_json j;                   // 创建json结构
    if (!file.is_open())
    {
        throw std::runtime_error("无法打开文件: " + jsonPath);
    }
    bhc_json in;
    file >> in; // 读取 JSON 数据
    file.close();

    // 解析线程数
    if (in.contains("NumThreads"))
    {
        this->setNumThreads(in["NumThreads"].get<int>());
    }

    // 解析频率点
    if (in.contains("freq"))
    {
        this->set_Freq(in["freq"].get<double>());
    }
    
    // 解析是否输出声压
    if (in.contains("is_outpres"))
    {
        this->set_outpres_enable(in["is_outpres"].get<bool>());
    }

    // 解析是否计算振速
    if (in.contains("is_Velocity"))
    {
        this->set_Velocity_enable(in["is_Velocity"].get<bool>());
    }

    if (in.contains("Box"))
    {
        double r = in["Box"]["r"].get<double>();
        double z = in["Box"]["z"].get<double>();
        this->set_Box(r, z);
    }
    if (in.contains("deltas"))
    {
        this->set_Deltas(in["deltas"].get<double>());
    }

    // 调用各个模块的逆向解析函数
    json_to_BeamType(in);
    json_to_positions(in);
    json_to_ssp(in);
    json_to_boundary(in);
    json_to_angles(in);
    json_to_refl(in);
    json_to_SBP(in);

    // for (int i = 0; i < params->Bot.size(); i++)
    // {
    //     std::cout << "Bot(i" << "):" << params->Bot[i].x.transpose() << std::endl;
    // }
}

void bhc_interface::from_env(const std::string &envPath) // 从.env读取参数并转换为json
{
    // 读取.env文件内容
    std::ifstream envFile(envPath);
    if (!envFile.is_open())
    {
        throw std::runtime_error("无法打开.env文件: " + envPath);
    }

    // 创建JSON对象
    bhc_json in;
    in["NumThreads"] = 1; // 默认线程数为1
    int Npts; // 各种点数

    std::string line;
    // 解析标题
    std::string title;
    std::getline(envFile, title, '\'');
    std::getline(envFile, title, '\'');
    in["Title"] = title;
    std::getline(envFile, line, '\n');

    // 解析频率
    double freq;
    envFile >> freq;
    in["freq"] = freq;
    std::getline(envFile, line, '\n');

    // 解析介质数量
    int NMedia;
    envFile >> NMedia;
    in["NMedia"] = NMedia;
    std::getline(envFile, line, '\n');

    // 解析SSP选项
    std::string SSPOpt;
    std::getline(envFile, SSPOpt, '\'');
    std::getline(envFile, SSPOpt, '\'');
    std::getline(envFile, line, '\n');

    if (SSPOpt[0] == 'C')
    {
        in["SSP"]["interpType"] = "cLinear";
    }
    else if (SSPOpt[0] == 'N')
    {
        in["SSP"]["interpType"] = "n2Linear";
    }
    else if (SSPOpt[0] == 'P')
    {
        in["SSP"]["interpType"] = "cPCHIP";
    }
    else if (SSPOpt[0] == 'S')
    {
        in["SSP"]["interpType"] = "cCubic";
    }
    else if (SSPOpt[0] == 'A')
    {
        in["SSP"]["interpType"] = "Analytic";
    }
    else if (SSPOpt[0] == 'Q')
    {
        in["SSP"]["interpType"] = "Quad";
    }
    else
    {
        in["SSP"]["interpType"] = "cLinear";
    }

    if (SSPOpt[1] == 'V')
    {
        in["Boudnary"]["Surface"]["type"] = "vacuum";
        in["Boudnary"]["Surface"]["InputType"] = "None";
        // 赋值为空向量
        in["Boudnary"]["Surface"]["Shape"]["Distance"] = std::vector<double>();
        in["Boudnary"]["Surface"]["Shape"]["Depth"] = std::vector<double>();
    }

    // 解析顶部空间
    if (SSPOpt[1] == 'A'){
        in["Boudnary"]["Surface"]["type"] = "halfspace";
        double depth, alphaR = 340.0, betaR = 0.0, rhoR = 0.00129, alphaI = 0.0, betaI = 0.0;
        std::getline(envFile, line, '\n');
        std::istringstream iss(line);
        iss >> depth >> alphaR >> betaR >> rhoR >> alphaI >> betaI;
        in["Boudnary"]["Surface"]["halfspace"]["Depth"] = depth;
        in["Boudnary"]["Surface"]["halfspace"]["AlphaR"] = alphaR;
        in["Boudnary"]["Surface"]["halfspace"]["BetaR"] = betaR;
        in["Boudnary"]["Surface"]["halfspace"]["Density"] = rhoR;
        in["Boudnary"]["Surface"]["halfspace"]["AlphaI"] = alphaI;
        in["Boudnary"]["Surface"]["halfspace"]["BetaI"] = betaI;
    }
    else if (SSPOpt[1] == 'V'){
        in["Boudnary"]["Surface"]["type"] = "vacuum";
    }
    else if (SSPOpt[1] == 'R'){
        in["Boudnary"]["Surface"]["type"] = "ragid";
    }
    else if (SSPOpt[1] == 'F'){
        in["Boudnary"]["Surface"]["type"] = "file";
        std::string trcPath = envPath.substr(0, envPath.length() - 4) + ".trc";
        std::ifstream trcFile(trcPath);
        if (!trcFile.is_open()){
            throw std::runtime_error("无法打开.trc文件: " + trcPath);
        }
        trcFile >> Npts;
        std::getline(trcFile, line);
        std::vector<double> thetas, Rs, phis;
        double theta, R, phi;

        for (int i = 0; i < Npts; ++i) {
            trcFile >> theta >> R >> phi;
            std::getline(trcFile, line);
            thetas.push_back(theta);
            Rs.push_back(R);
            phis.push_back(phi*DegRad);
        }
        trcFile.close();
        in["ReflCoef"]["Surface"]["theta"] = thetas;
        in["ReflCoef"]["Surface"]["R"] = Rs;
        in["ReflCoef"]["Surface"]["phi"] = phis;
    }

    if (SSPOpt[2] == 'W')
    {
        in["SSP"]["AttnUnit"] = "dB/lambda";
    }
    else if (SSPOpt[2] == 'N')
    {
        in["SSP"]["AttnUnit"] = "Nepers/m";
    }
    else if (SSPOpt[2] == 'F')
    {
        in["SSP"]["AttnUnit"] = "dB/m/kHz";
    }
    else if (SSPOpt[2] == 'M' || SSPOpt[2] == 'm')
    {
        in["SSP"]["AttnUnit"] = "dB/m";
    }
    else if (SSPOpt[2] == 'Q')
    {
        in["SSP"]["AttnUnit"] = "Quality_Factor";
    }
    else if (SSPOpt[2] == 'L')
    {
        in["SSP"]["AttnUnit"] = "Params_Lose";
    }
    else
    {
        in["SSP"]["AttnUnit"] = "dB/lambda";
    }

    if (SSPOpt.length()>3 && SSPOpt[3] == 'T'){
        in["SSP"]["Thorp"] = true;
    }else{
        in["SSP"]["Thorp"] = false;
    }

    if (SSPOpt.length()>4 && (SSPOpt[4] == '*' || SSPOpt[4] == '~')){
        std::string atiPath = envPath.substr(0, envPath.length() - 4) + ".ati";
        std::ifstream atiFile(atiPath);
        if (!atiFile.is_open()){
            throw std::runtime_error("无法打开.ati文件: " + atiPath);
        }
        std::string InputType;
        std::getline(atiFile, InputType, '\'');
        std::getline(atiFile, InputType, '\'');
        std::getline(atiFile, line, '\n');
        if (InputType[0] == 'C'){
            in["Boudnary"]["Surface"]["InputType"] = "Curve";
        }
        else {
            in["Boudnary"]["Surface"]["InputType"] = "Linear";
        }
        std::vector<double> Ranges, Depths;
        double Range, Depth;
        atiFile >> Npts;
        std::getline(atiFile, line, '\n');
        for (int i = 0; i < Npts; i++){
            atiFile >> Range >> Depth;
            Ranges.push_back(Range * 1e3);
            Depths.push_back(Depth);
        }
        in["Boudnary"]["Surface"]["Shape"]["Distance"] = Ranges;
        in["Boudnary"]["Surface"]["Shape"]["Depth"] = Depths;
    }
    else{
        in["Boudnary"]["Surface"]["InputType"] = "None";
        in["Boudnary"]["Surface"]["Shape"]["Distance"] = std::vector<double>();
        in["Boudnary"]["Surface"]["Shape"]["Depth"] = std::vector<double>();
    }


    // 解析深度和声速剖面
    double Sigma, depth;
    envFile >> Npts >> Sigma >> depth;
    std::getline(envFile, line, '\n');

    std::vector<double> zVec, cVec, alphaRVec, betaRVec, rhoVec, alphaIVec, betaIVec;

    for (int iz = 0; iz < 9999; iz++)
    {
        // Read SSP data from file
        double z, alphaR = 1500, betaR = 0, rhoR = 1, alphaI = 0, betaI = 0;
        std::complex<double> c, cz;

        // Assuming ENVFile is the input file stream
        // READ(ENVFile, ...) -> Read data from file
        std::getline(envFile, line, '\n');
        std::istringstream iss(line);
        iss >> z >> alphaR >> betaR >> rhoR >> alphaI >> betaI;
        zVec.push_back(z);
        cVec.push_back(alphaR);
        betaRVec.push_back(betaR);
        rhoVec.push_back(rhoR);
        alphaIVec.push_back(alphaI);
        betaIVec.push_back(betaI);
        // ENVFile >> SSP.z[iz] >> alphaR;// >> betaR >> rhoR >> alphaI >> betaI;

        // For simplicity, assuming data reading from file is handled here

        // Write data to output file
        // std::cout << z << "\t" << alphaR << "\t" << betaR << "\t" << rhoR << "\t" << alphaI << "\t" << betaI << std::endl;

        // Verify depth monotonicity
        if (iz > 0)
        {
            if (zVec[iz] <= zVec[iz - 1])
            {
                std::cout << "Bad depth in SSP: " << zVec[iz] << std::endl;
                // Handle error condition
                // 给出error并停止
                std::cerr << "Error: ReadSSP: The depths in the SSP must be monotone increasing" << std::endl;
            }
        }

        // Check if last point is read
        if (std::abs(z - depth) < 100.0 * std::numeric_limits<double>::epsilon())
        {
            break;
        }
    }
    in["SSP"]["Dim1"]["Depth"] = zVec;
    in["SSP"]["Dim1"]["C"] = cVec;
    in["SSP"]["Dim1"]["BetaR"] = betaRVec;
    in["SSP"]["Dim1"]["Density"] = rhoVec;
    in["SSP"]["Dim1"]["AlphaI"] = alphaIVec;
    in["SSP"]["Dim1"]["BetaI"] = betaIVec;

    if (SSPOpt[0] == 'Q'){
        std::string sspPath = envPath.substr(0, envPath.length() - 4) + ".ssp";
        std::ifstream SSPFile(sspPath);
        if (!SSPFile.is_open()){
            throw std::runtime_error("无法打开.ssp文件: " + sspPath);
        }
        SSPFile >> Npts;
        std::getline(SSPFile, line); // read the rest of the line
        std::vector<double> rVec;
        double r;
        for (int ir = 0; ir < Npts; ir++){
            SSPFile >> r;
            rVec.push_back(r * 1e3);
        }
        std::getline(SSPFile, line); // read the rest of the line
        in["SSP"]["Dim2"]["Distance"] = rVec;
        std::vector<std::vector<double>> cMat(zVec.size(), std::vector<double>(Npts));

        for (int iz2 = 0; iz2 < zVec.size(); ++iz2)
        {
            for (int iSegT = 0; iSegT < Npts; ++iSegT)
            {
                SSPFile >> cMat[iz2][iSegT];
            }
            std::getline(SSPFile, line); // read the rest of the line
        }
        in["SSP"]["Dim2"]["C2D"] = cMat;
        in["SSP"]["Dim2"]["Distance"] = rVec;
    }
    else{
        in["SSP"]["Dim2"]["Distance"] = std::vector<double>();
        in["SSP"]["Dim2"]["C2D"] = std::vector<std::vector<double>>();
    }

    // 解析底部类型
    std::string bottomType;
    std::getline(envFile, bottomType, '\'');
    std::getline(envFile, bottomType, '\'');
    std::getline(envFile, line, '\n');
    if (bottomType[0] == 'A'){
        in["Boudnary"]["Bottom"]["type"] = "halfspace";
        double depth, alphaR = 1500.0, betaR = 0.0, rhoR = 1.0, alphaI = 0.0, betaI = 0.0;
        std::getline(envFile, line, '\n');
        std::istringstream iss(line);
        iss >> depth >> alphaR >> betaR >> rhoR >> alphaI >> betaI;
        in["Boudnary"]["Bottom"]["halfspace"]["Depth"] = depth;
        in["Boudnary"]["Bottom"]["halfspace"]["AlphaR"] = alphaR;
        in["Boudnary"]["Bottom"]["halfspace"]["BetaR"] = betaR;
        in["Boudnary"]["Bottom"]["halfspace"]["Density"] = rhoR;
        in["Boudnary"]["Bottom"]["halfspace"]["AlphaI"] = alphaI;
        in["Boudnary"]["Bottom"]["halfspace"]["BetaI"] = betaI;
    }
    else if (bottomType[0] == 'V'){
        in["Boudnary"]["Bottom"]["type"] = "vacuum";
    }
    else if (bottomType[0] == 'R'){
        in["Boudnary"]["Bottom"]["type"] = "ragid";
    }
    else if (bottomType[0] == 'F'){
        in["Boudnary"]["Bottom"]["type"] = "file";
        std::string brcPath = envPath.substr(0, envPath.length() - 4) + ".brc";
        std::ifstream brcFile(brcPath);
        if (!brcFile.is_open()){
            throw std::runtime_error("无法打开.brc文件: " + brcPath);
        }
        brcFile >> Npts;
        std::getline(brcFile, line);
        std::vector<double> thetas, Rs, phis;
        double theta, R, phi;

        for (int i = 0; i < Npts; ++i) {
            brcFile >> theta >> R >> phi;
            std::getline(brcFile, line);
            thetas.push_back(theta);
            Rs.push_back(R);
            phis.push_back(phi*DegRad);
        }
        brcFile.close();
        in["ReflCoef"]["Bottom"]["theta"] = thetas;
        in["ReflCoef"]["Bottom"]["R"] = Rs;
        in["ReflCoef"]["Bottom"]["phi"] = phis;
    }
    

    if ((bottomType.length() == 2) && ((bottomType[1] == '*') || (bottomType[1] == '~'))){
        std::string btyPath = envPath.substr(0, envPath.length() - 4) + ".bty";
        std::ifstream btyFile(btyPath);
        if (!btyFile.is_open()){
            throw std::runtime_error("无法打开.bty文件: " + btyPath);
        }
        std::string InputType;
        std::getline(btyFile, InputType, '\'');
        std::getline(btyFile, InputType, '\'');
        std::getline(btyFile, line, '\n');
        if (InputType[0] == 'C'){
            in["Boudnary"]["Bottom"]["InputType"] = "Curve";
        }
        else {
            in["Boudnary"]["Bottom"]["InputType"] = "Linear";
        }
        std::vector<double> Ranges, Depths;
        double Range, Depth;
        btyFile >> Npts;
        std::getline(btyFile, line, '\n');
        for (int i = 0; i < Npts; i++){
            btyFile >> Range >> Depth;
            Ranges.push_back(Range * 1e3);
            Depths.push_back(Depth);
        }
        in["Boudnary"]["Bottom"]["Shape"]["Distance"] = Ranges;
        in["Boudnary"]["Bottom"]["Shape"]["Depth"] = Depths;
    }
    else{
        in["Boudnary"]["Bottom"]["InputType"] = "None";
        in["Boudnary"]["Bottom"]["Shape"]["Distance"] = std::vector<double>();
        in["Boudnary"]["Bottom"]["Shape"]["Depth"] = std::vector<double>();
    }
    

    // 解析源深度
    int NSD;
    envFile >> NSD;
    std::getline(envFile, line, '\n');

    double srcDepth;
    std::vector<double> srcDepthVec;
    envFile >> srcDepth;
    srcDepthVec.push_back(srcDepth);
    in["SrcDepth"] = srcDepthVec;
    std::getline(envFile, line, '\n');

    // 解析接收器深度

    int NRD;
    envFile >> NRD;
    std::getline(envFile, line, '\n');

    double recvDepthStart, recvDepthEnd;

    if (NRD == 1)
    {
        // 单深度模式：只读取一个深度值
        std::vector<double> depths;
        envFile >> recvDepthStart;
        depths.push_back(recvDepthStart);
        in["RecvDepth"] = depths;
        std::getline(envFile, line, '\n');
    }
    else
    {
        // 多深度模式
        std::string line;
        std::getline(envFile, line);
        std::istringstream iss(line.substr(0, line.find('!')));

        std::vector<double> depths;
        double temp;
        while (iss >> temp)
        {
            depths.push_back(temp);
        }

        if (depths.size() == 2)
        {
            // 只有2个数字：作为start和end
            recvDepthStart = depths[0];
            recvDepthEnd = depths[1];
            in["RecvDepth"] = {{"Start", recvDepthStart}, {"End", recvDepthEnd}, {"NRz", NRD}};
        }
        else if (depths.size() > 2)
        {
            // 多个数字：作为自定义深度序列
            in["RecvDepth"] = depths;
        }
    }

    // 解析接收器范围
    int NR;
    envFile >> NR;
    std::getline(envFile, line, '\n');

    double recvRangeStart, recvRangeEnd;
    // envFile >> recvRangeStart >> recvRangeEnd;
    // in["RecvRange"] = {{"Start", recvRangeStart * 1e3}, {"End", recvRangeEnd * 1e3}, {"NRr", NR}};
    // std::getline(envFile, line, '\n');

    if (NR == 1)
    {
        // 单距离模式：只读取一个距离值
        std::vector<double> ranges;
        envFile >> recvRangeStart;
        ranges.push_back(recvRangeStart);
        in["RecvRange"] = ranges;
        std::getline(envFile, line, '\n');
    }
    else
    {
        // 多距离模式
        std::string line;
        std::getline(envFile, line);
        std::istringstream iss(line.substr(0, line.find('!')));

        std::vector<double> ranges;
        double temp;
        while (iss >> temp)
        {
            ranges.push_back(temp * 1e3);
        }

        if (ranges.size() == 2)
        {
            // 只有2个数字：作为start和end
            recvRangeStart = ranges[0];
            recvRangeEnd = ranges[1];
            in["RecvRange"] = {{"Start", recvRangeStart}, {"End", recvRangeEnd}, {"NRr", NR}};
        }
        else if (ranges.size() > 2)
        {
            // 多个数字：作为自定义深度序列
            in["RecvRange"] = ranges;
        }
    }

    // 解析运行类型
    std::string runType;
    std::getline(envFile, runType, '\'');
    std::getline(envFile, runType, '\'');
    // in["RunType"] = (runType[0] == 'C') ? "Coherent" : "Incoherent";
    if (runType[0] == 'C')
    {
        in["RunType"] = "Coherent";
    }
    else if (runType[0] == 'I')
    {
        in["RunType"] = "Incoherent";
    }
    else if (runType[0] == 'S')
    {
        in["RunType"] = "SemiCoherent";
    }
    else if (runType[0] == 'R')
    {
        in["RunType"] = "Ray";
    }
    else if (runType[0] == 'E')
    {
        in["RunType"] = "EigenRay";
    }
    else
    {
        // error 没有这个类型
        std::cerr << "Error: No this run type: " << in["RunType"] << std::endl;
    }
    // 判断 runType 长度，根据情况设置 in["BeamType"]
    if (runType.length() > 1)
    {
        in["BeamType"] = std::string(1, runType[1]);
    }
    else
    {
        in["BeamType"] = "G";
    }
    std::getline(envFile, line, '\n');

    if (runType.length() > 2 && (runType[2] == '*' || runType[2] == '~'))
    {
        std::string sbpPath = envPath.substr(0, envPath.length() - 4) + ".sbp";
        std::ifstream sbpFile(sbpPath);
        if (!sbpFile.is_open())
        {
            throw std::runtime_error("无法打开.sbp文件: " + sbpPath);
        }
        sbpFile >> Npts;
        std::getline(sbpFile, line, '\n');
        std::vector<double> thetas, pats;
        double theta, pat;
        for (int i = 0; i < Npts; ++i)
        {
            sbpFile >> theta >> pat;
            std::getline(sbpFile, line, '\n');
            thetas.push_back(theta);
            pats.push_back( std::pow(10, pat / 20));
        }
        sbpFile.close();
        in["SBP"]["theta"] = thetas;
        in["SBP"]["pat"] = pats;
    }

    // 解析射线数量
    int NumRays;
    envFile >> NumRays;
    in["Angles"]["NumRays"] = NumRays;
    std::getline(envFile, line, '\n');

    // 解析射线角度范围
    double alpha1, alpha2;
    if (NumRays == 1)
    {
        // 单角度模式：只读取一个角度值
        std::vector<double> alphas;
        envFile >> alpha1;
        alphas.push_back(alpha1);
        in["Angles"] = alphas;
        std::getline(envFile, line, '\n');
    }
    else
    {
        // 多距离模式
        std::string line;
        std::getline(envFile, line);
        std::istringstream iss(line.substr(0, line.find('!')));

        std::vector<double> alphas;
        double alpha;
        while (iss >> alpha)
        {
            alphas.push_back(alpha);
        }

        if (alphas.size() == 2)
        {
            // 只有2个数字：作为start和end
            alpha1 = alphas[0];
            alpha2 = alphas[1];
            in["Angles"] = {{"Start", alpha1}, {"End", alpha2}, {"NumRays", NumRays}};
        }
        else if (alphas.size() > 2)
        {
            // 多个数字：作为自定义角度序列
            in["Angles"] = alphas;
        }
    }

    // 解析步长和盒子大小
    double deltas, zBox, rBox;
    envFile >> deltas >> zBox >> rBox;
    in["deltas"] = deltas;
    in["Box"] = {{"z", zBox}, {"r", rBox}};
    std::getline(envFile, line, '\n');

    envFile.close();

    // 解析线程数
    if (in.contains("NumThreads"))
    {
        this->setNumThreads(in["NumThreads"].get<int>());
    }

    // 解析频率点
    if (in.contains("freq"))
    {
        this->set_Freq(in["freq"].get<double>());
    }

    // 解析是否计算振速
    if (in.contains("is_Velocity"))
    {
        this->set_Velocity_enable(in["is_Velocity"].get<bool>());
    }
    if (in.contains("Box"))
    {
        double r = in["Box"]["r"].get<double>();
        double z = in["Box"]["z"].get<double>();
        this->set_Box(r, z);
    }
    if (in.contains("deltas"))
    {
        this->set_Deltas(in["deltas"].get<double>());
    }

    // 调用各个模块的逆向解析函数
    json_to_BeamType(in);
    json_to_positions(in);
    json_to_ssp(in);
    json_to_boundary(in);
    json_to_angles(in);
    json_to_refl(in);
    json_to_SBP(in);

    // for (int i = 0; i < params->Bot.size(); i++)
    // {
    //     std::cout << "Bot(i" << "):" << params->Bot[i].x.transpose() << std::endl;
    // }

    // 将JSON写入文件
    std::ofstream jsonFile(envPath + ".json");
    if (jsonFile.is_open())
    {
        jsonFile << in.dump(4);
        jsonFile.close();
    }
}

void bhc_interface::to_json(const std::string &jsonPath) const // 将参数写入json
{
    auto &params = this->getParams_const(); // 获取参数的常量引用
    bhc_json out;
    out["NumThreads"] = this->NumThreads;                                        // 线程数
    out["freq"] = params.freqinfo->freq;                                         // 频率
    params.is_Velocity ? out["is_Velocity"] = true : out["is_Velocity"] = false; // 是否计算振速
    out["Box"]["r"] = params.Beam->Box.r / 1000;
    out["Box"]["z"] = params.Beam->Box.z;
    out["deltas"] = params.Beam->deltas; // 步距

    BeamType_to_json(out);  // 选项
    positions_to_json(out); // 位置
    boundary_to_json(out);  // 边界条件
    angles_to_json(out);    // 角度
    ssp_to_json(out);       // SSP

    refl_to_json(out); // 反射系数
    SBP_to_json(out);  // 指向性

    // 完善所有接口

    std::ofstream file(jsonPath); // 打开文件流
    if (file.is_open())
    {
        file << out.dump(4); // 写入
        file.close();        // 关闭文件流
    }
}
