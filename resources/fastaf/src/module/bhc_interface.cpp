#include "bhc_interface.h"
#include "FastAcoustic.h"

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
// #include <unistd.h>
#include "output_ray.hpp"
#include "output_field.hpp"
#include "output_arr.hpp"
#include "output_EigenRay.hpp"
#include "run.h"
#include "bisection_arrivals.h"
#include "tx_vertical_array.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace
{
constexpr double kFeatureRangeLimitM = 1.0e7;
constexpr double kFeatureVerticalEps = 1.0e-12;
constexpr double kFeatureRadToDeg = 57.29577951308232;

int FeatureSign(double value)
{
    if (value > kFeatureVerticalEps) return 1;
    if (value < -kFeatureVerticalEps) return -1;
    return 0;
}

bool IsValidFeaturePoint(const Ray2DPoint& point)
{
    return std::isfinite(point.x(0)) &&
           std::isfinite(point.x(1)) &&
           point.x(0) >= 0.0 &&
           point.x(1) >= 0.0 &&
           point.x(0) <= kFeatureRangeLimitM;
}

const char* FeatureEventName(bool isStart,
                             bool isEnd,
                             bool isSurfaceBounce,
                             bool isBottomBounce,
                             bool isWaterTurn)
{
    if (isStart) return "START";
    if (isSurfaceBounce) return "SURFACE_BOUNCE";
    if (isBottomBounce) return "BOTTOM_BOUNCE";
    if (isWaterTurn) return "WATER_TURN";
    if (isEnd) return "END";
    return "SAMPLE";
}

struct FastCrossingCollection
{
    std::vector<FastTargetDepthCrossing> crossings;
    double max_range_km = 0.0;
};

/**
 * 计算B型笛卡尔几何高斯束在声线中心处的非相干单声线相对能量。
 *
 * 公式直接对应 InfluenceGeoCore() 与 ScalePressure()：包含声源发射角因子、
 * 边界反射后的 Amp、复时延中的介质衰减、高斯束最小宽度以及点声源的
 * 1/r 能量扩展。sigmaOriginal 中的 |q| 与几何扩展分母可代数消去，因此
 * 焦散处无需人为设置 qFloor，结果仍保持有限。返回值仅用于同一次快速
 * 计算内的相对归一化，不作为具有绝对量纲的声强输出。
 */
double ComputeGaussianCenterRawEnergy(
    const FastTargetDepthCrossing& crossing,
    double launchAngleRad,
    double deltaAlphaRad,
    double sourceSoundSpeed,
    double frequencyHz,
    bool lineSource)
{
    if (!(crossing.range_km > 0.0) || !(crossing.sound_speed > 0.0) ||
        !(sourceSoundSpeed > 0.0) || !(frequencyHz > 0.0) ||
        !(std::abs(deltaAlphaRad) > 0.0))
    {
        return 0.0;
    }

    constexpr double kTwoPi = 6.28318530717958647692;
    const double gaussScale = std::sqrt(kTwoPi);
    double ratio = lineSource
        ? 1.0
        : std::sqrt(std::abs(std::cos(launchAngleRad)));
    ratio /= gaussScale;

    const double angularScale =
        std::abs(deltaAlphaRad) / sourceSoundSpeed;
    const double sigmaOriginal =
        std::abs(crossing.q_scalar) * angularScale;
    const double wavelength = crossing.sound_speed / frequencyHz;
    const double sigmaLimit = std::min(
        std::max(0.0, 0.2 * frequencyHz * crossing.tau_real),
        kTwoPi * 0.5 * wavelength);
    const double sigma = std::max(sigmaOriginal, sigmaLimit);
    if (!(sigma > 0.0) || !std::isfinite(sigma))
    {
        return 0.0;
    }

    const double omega = kTwoPi * frequencyHz;
    const double attenuationExponent = std::max(
        -700.0,
        std::min(700.0, 2.0 * omega * crossing.tau_imag));
    const double attenuationEnergy = std::exp(attenuationExponent);
    const double rangeM = crossing.range_km * 1000.0;
    const double energy =
        ratio * ratio *
        crossing.sound_speed * crossing.amp * crossing.amp *
        angularScale / sigma *
        attenuationEnergy * gaussScale / rangeM;
    return std::isfinite(energy) && energy > 0.0 ? energy : 0.0;
}

/**
 * 逐根声线一次扫描并直接插值目标深度交点。这里不构造完整特征点副本，也不
 * 按直达、会聚、反弹重复扫描轨迹；分类所需计数随声线传播顺序同步累计。
 */
FastCrossingCollection CollectFastTargetDepthCrossings(
    const RayInfo& rayInfo,
    double targetDepthM,
    const parameters& params)
{
    FastCrossingCollection result;
    result.crossings.reserve(static_cast<size_t>(std::max(0, rayInfo.NRays)) * 8U);

    for (int rayIndex = 0; rayIndex < rayInfo.NRays; ++rayIndex)
    {
        const auto& ray = rayInfo.rayResult[rayIndex];
        if (ray.Ray == nullptr || ray.Nsteps <= 1) continue;

        int previousIndex = -1;
        int previousVerticalSign = 0;
        int turnCount = 0;

        for (int stepIndex = 0; stepIndex < ray.Nsteps; ++stepIndex)
        {
            const auto& current = ray.Ray[stepIndex];
            if (!IsValidFeaturePoint(current)) continue;

            result.max_range_km = std::max(
                result.max_range_km, current.x(0) / 1000.0);
            const int currentVerticalSign = FeatureSign(current.t(1));
            if (previousIndex < 0)
            {
                previousIndex = stepIndex;
                if (currentVerticalSign != 0)
                {
                    previousVerticalSign = currentVerticalSign;
                }
                continue;
            }

            const auto& previous = ray.Ray[previousIndex];
            const bool boundaryChanged =
                current.NumTopBnc != previous.NumTopBnc ||
                current.NumBotBnc != previous.NumBotBnc;
            const bool isWaterTurn =
                !boundaryChanged && previousVerticalSign != 0 &&
                currentVerticalSign != 0 &&
                previousVerticalSign != currentVerticalSign;
            const int segmentTurnCount = turnCount + (isWaterTurn ? 1 : 0);

            const double depthDelta = current.x(1) - previous.x(1);
            if (std::abs(depthDelta) > 1.0e-12)
            {
                const double previousOffset = previous.x(1) - targetDepthM;
                const double currentOffset = current.x(1) - targetDepthM;
                if (previousOffset == 0.0 || currentOffset == 0.0 ||
                    previousOffset * currentOffset < 0.0)
                {
                    const double t = (targetDepthM - previous.x(1)) / depthDelta;
                    if (t >= 0.0 && t <= 1.0)
                    {
                        FastTargetDepthCrossing crossing;
                        crossing.ray_id = rayIndex;
                        crossing.angle_index = rayIndex;
                        crossing.launch_angle_deg = ray.SrcDeclAngle;
                        crossing.range_km =
                            (previous.x(0) + t *
                                (current.x(0) - previous.x(0))) / 1000.0;
                        crossing.amp = previous.Amp + t *
                            (current.Amp - previous.Amp);
                        const double qr = previous.q(0) + t *
                            (current.q(0) - previous.q(0));
                        const double qz = previous.q(1) + t *
                            (current.q(1) - previous.q(1));
                        crossing.q_abs = std::sqrt(qr * qr + qz * qz);
                        crossing.q_scalar = qr;
                        crossing.sound_speed = previous.c + t *
                            (current.c - previous.c);
                        crossing.tau_real = previous.tau.real() + t *
                            (current.tau.real() - previous.tau.real());
                        crossing.tau_imag = previous.tau.imag() + t *
                            (current.tau.imag() - previous.tau.imag());
                        crossing.vertical_direction =
                            depthDelta > 0.0 ? 1 : -1;
                        crossing.top_bounces = std::max(
                            previous.NumTopBnc, current.NumTopBnc);
                        crossing.bottom_bounces = std::max(
                            previous.NumBotBnc, current.NumBotBnc);
                        crossing.turn_count = segmentTurnCount;
                        if (is_GaussianGeomInfl(*params.Beam))
                        {
                            crossing.raw_effective_energy =
                                ComputeGaussianCenterRawEnergy(
                                    crossing,
                                    ray.SrcDeclAngle / kFeatureRadToDeg,
                                    params.Angles->Dalpha,
                                    ray.Ray[0].c,
                                    params.freqinfo->freq,
                                    params.Beam->SourceType ==
                                        Source_Mode::MODE_X_Line);
                        }
                        if (std::isfinite(crossing.range_km) &&
                            std::isfinite(crossing.amp) &&
                            crossing.range_km >= 0.0)
                        {
                            result.crossings.push_back(crossing);
                        }
                    }
                }
            }

            if (isWaterTurn) ++turnCount;
            previousIndex = stepIndex;
            if (currentVerticalSign != 0)
            {
                previousVerticalSign = currentVerticalSign;
            }
        }
    }

    // 对全部边界多途统一归一化，而不是只归一化“一次海底反射”。浅海中仍
    // 保持高有效能量的多次海面/海底反射由此可以进入同一置信度评价体系。
    double maximumBoundaryEnergy = 0.0;
    for (const auto& crossing : result.crossings)
    {
        if (crossing.top_bounces + crossing.bottom_bounces > 0)
        {
            maximumBoundaryEnergy = std::max(
                maximumBoundaryEnergy, crossing.raw_effective_energy);
        }
    }
    if (maximumBoundaryEnergy > 0.0)
    {
        for (auto& crossing : result.crossings)
        {
            if (crossing.top_bounces + crossing.bottom_bounces > 0)
            {
                crossing.normalized_effective_amp = std::sqrt(std::max(
                    0.0,
                    crossing.raw_effective_energy / maximumBoundaryEnergy));
            }
        }
    }
    return result;
}
}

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
    : params(nullptr)
    , output(nullptr)
    , impl(std::make_unique<bhc_interface_PIMPL>())
    , threadPool(nullptr)  // 没有传入线程池时设置为 nullptr
{
    this->init();  // 初始化
}

bhc_interface::bhc_interface(ThreadPool& pool)
    : params(nullptr)
    , output(nullptr)
    , impl(std::make_unique<bhc_interface_PIMPL>())
    , threadPool(&pool)  // 初始化传入的线程池引用
{
    this->init();  // 初始化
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
    // ** 可注释掉
    // 释放workMem Ray
    if (this->workMem_Ray != nullptr)
    {
       delete[]this->workMem_Ray;
       this->workMem_Ray = nullptr;
    }
    // 释放output的各个成员变量的内存
    this->impl->OUTPUT_ARR.Finalize(*this->output);
    this->impl->OUTPUT_EIGEN.Finalize(*this->output);
    this->impl->OUTPUT_FIELD.Finalize(*this->output);
    this->impl->OUTPUT_RAY.Finalize(*this->output);
    delete this->output;
}

void bhc_interface::init() // 初始化
{
    // 构造尚未完成时不会调用本类析构；全部默认值建立成功前由局部 RAII 持有资源。
    auto ownedParams = std::make_unique<parameters>();
    auto ownedOutput = std::make_unique<bhc_output>();
    auto frequency = std::make_unique<FreqInfo>();
    auto position = std::make_unique<Position>();
    auto beam = std::make_unique<BeamStructure>();
    auto ssp = std::make_unique<SSPStructure>();
    auto angles = std::make_unique<AnglesStructure>();
    auto boundary = std::make_unique<BdryType>();
    auto sourceBeam = std::make_unique<SrcBmPat>();
    this->params = ownedParams.get();
    this->output = ownedOutput.get();
    this->params->freqinfo = frequency.get();
    this->params->Pos = position.get();
    this->params->Beam = beam.get();
    this->params->SSP = ssp.get();
    this->params->Angles = angles.get();
    this->params->Bdry = boundary.get();
    this->params->SBP = sourceBeam.get();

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
    impl->INPUT_BEAM.Default(params);
    impl->INPUT_SSP.Default(params);
    impl->INPUT_BOUNDARY.Default(params);
    impl->INPUT_ANGLES.Default(params);
    impl->INPUT_SZ_RZ_RR.Default(params);
    impl->INPUT_REFLCOEF.Default(params);
    impl->INPUT_SBP.Default(params);
    impl->INPUT_FREQ.Default(params);

    // output初始化
    impl->OUTPUT_RAY.Init(output);
    impl->OUTPUT_FIELD.Init(output);
    impl->OUTPUT_ARR.Init(output);
    // 保持既有公开裸指针布局与成功构造后的销毁顺序，仅在无失败操作之后交出拥有权。
    frequency.release();
    position.release();
    beam.release();
    ssp.release();
    angles.release();
    boundary.release();
    sourceBeam.release();
    ownedParams.release();
    ownedOutput.release();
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
    if (is_MODE_Ray(*params.Beam))
    {
        if (this->workMem_Ray != nullptr)
        {
            delete[] this->workMem_Ray;
            this->workMem_Ray = nullptr; // 将指针置为 nullptr 以避免悬挂指针
        }
        this->workMem_Ray = new Ray2DPoint[this->NumThreads * MaxN]; // 分配共享内存区域

        impl->OUTPUT_RAY.Preprocess(params, output);
    }
    else if (params.Beam->RunType == Run_Mode::MODE_E_EigenRay) {
        impl->OUTPUT_EIGEN.Preprocess(params, output);
    }
    else if (params.Beam->RunType == Run_Mode::MODE_EA_EigenRay_Arrivals) {
        impl->OUTPUT_ARR.Preprocess(params, output);
        impl->OUTPUT_EIGEN.Preprocess(params, output);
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
    // std::cout << "Total tasks: " << this->totalTasks << std::endl;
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
    const auto &input = this->getParams_const();
    if (input.hfmReverbOutput) {
        if (!is_MODE_Ray(*input.Beam) || input.freqinfo->Nfreq != 1)
            throw std::invalid_argument("HfmReverb requires Ray tracing at a single center frequency");
        if (input.hfmEvents.includeVolume && (!std::isfinite(input.hfmEvents.volumeSampleStepM) || input.hfmEvents.volumeSampleStepM <= 0.0))
            throw std::invalid_argument("HfmEvents.VolumeSampleStepM must be finite and positive");
    }
    if(this->getParams_const().txVerticalArray.enable)
    {
        const auto &beam = *this->getParams_const().Beam;
        if (!is_MODE_Coherent(beam) &&
            !is_MODE_Incoherent(beam) &&
            !is_MODE_SemiCoherent(beam))
        {
            throw std::runtime_error(
                "TxVerticalArray supports Coherent, Incoherent, or SemiCoherent RunType");
        }
    }

    // 当前组合模式的事件格式按单个频率记录。宽带事件如何跨频率合成为最终 RL
    // 尚未定义，因此在入口处明确拒绝，避免只输出部分频率事件而不自知。
    if (this->getParams_const().combinedTLReverbOutput &&
        this->getParams_const().freqinfo->Nfreq > 1)
    {
        throw std::runtime_error(
            "CoherentReverb, IncoherentReverb, and SemiCoherentReverb "
            "currently require a single frequency");
    }

    if(this->getParams_const().freqinfo->Nfreq > 1)
    {
        this->runBroadbandField();
        return; 
    }
    this->setup();        // 配置
    this->clearResults(); // 清除结果

    auto &beam = this->getParams().Beam; // 获取参数的Beam
    if (is_MODE_Ray(*beam))
    {
        this->runRay(); // 计算声线
    }
    else if (is_MODE_Coherent(*beam) || is_MODE_Incoherent(*beam) || is_MODE_SemiCoherent(*beam))
    {
        this->runField(); // 计算相干/非相干/半相干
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

// 宽带运行函数
void bhc_interface::runBroadbandField()
{
    auto &paramsRef = this->getParams();
    auto &outputRef = this->getOutput();
    const int frequencyCount = paramsRef.freqinfo->Nfreq;

    if (frequencyCount <= 1 ||
        paramsRef.freqinfo->freqvec.size() != frequencyCount)
    {
        throw std::runtime_error("Invalid broadband frequency vector");
    }
    if (paramsRef.freqinfo->weights.size() != frequencyCount)
    {
        paramsRef.freqinfo->weights =
            VectorXd::Ones(frequencyCount) /
            static_cast<double>(frequencyCount);
    }
    if (paramsRef.is_Velocity)
    {
        throw std::runtime_error("Broadband velocity output is not supported");
    }
    if (!is_MODE_Coherent(*paramsRef.Beam) &&
        !is_MODE_Incoherent(*paramsRef.Beam) &&
        !is_MODE_SemiCoherent(*paramsRef.Beam))
    {
        throw std::runtime_error(
            "Broadband simulation requires Coherent, Incoherent, or SemiCoherent RunType");
    }

    const VectorXd frequencies = paramsRef.freqinfo->freqvec;
    const VectorXd weights = paramsRef.freqinfo->weights;
    std::vector<float> accumulatedIntensity;
    std::vector<std::vector<TxArrayElement>> weightsByFrequency;
    std::vector<std::vector<std::complex<float>>> sourceFieldsByFrequency;
    weightsByFrequency.reserve(static_cast<size_t>(frequencyCount));
    sourceFieldsByFrequency.reserve(static_cast<size_t>(frequencyCount));

    for (int ifreq = 0; ifreq < frequencyCount; ++ifreq)
    {
        const double frequency = frequencies(ifreq);
        if (!std::isfinite(frequency) || frequency <= 0.0)
        {
            throw std::runtime_error(
                "All broadband frequencies must be positive");
        }

        paramsRef.freqinfo->freq = frequency;
        this->setup();
        this->clearResults();
        this->runField();

        const size_t fieldSize =
            static_cast<size_t>(paramsRef.Pos->NRz_per_range) *
            static_cast<size_t>(paramsRef.Pos->NRr);
        if (paramsRef.txVerticalArray.enable)
        {
            const size_t sourceFieldSize =
                static_cast<size_t>(paramsRef.Pos->NSz) * fieldSize;
            sourceFieldsByFrequency.emplace_back(
                outputRef.u_AllSources,
                outputRef.u_AllSources + sourceFieldSize);
        }
        if (accumulatedIntensity.empty())
        {
            accumulatedIntensity.assign(fieldSize, 0.0f);
        }

        for (int iz = 0; iz < paramsRef.Pos->NRz_per_range; ++iz)
        {
            for (int ir = 0; ir < paramsRef.Pos->NRr; ++ir)
            {
                const size_t addr =
                    static_cast<size_t>(iz) * paramsRef.Pos->NRr + ir;
                std::complex<float> pressure(0.0f, 0.0f);
                if (paramsRef.txVerticalArray.enable)
                {
                    pressure = outputRef.u_VerticalArray.at(addr);
                }
                else
                {
                    for (int isz = 0; isz < paramsRef.Pos->NSz; ++isz)
                    {
                        pressure += outputRef.u_AllSources[
                            GetFieldAddr(isz, iz, ir, paramsRef.Pos)];
                    }
                }
                accumulatedIntensity[addr] +=
                    static_cast<float>(weights(ifreq) * std::norm(pressure));
            }
        }

        if (paramsRef.txVerticalArray.enable)
        {
            weightsByFrequency.push_back(outputRef.txArrayElements);
        }
    }

    outputRef.broadbandIntensity = std::move(accumulatedIntensity);
    outputRef.broadbandFrequencies.assign(
        frequencies.data(),
        frequencies.data() + frequencies.size());
    outputRef.broadbandWeights.assign(
        weights.data(),
        weights.data() + weights.size());
    outputRef.txArrayElementsByFrequency = std::move(weightsByFrequency);
    outputRef.broadbandSourceFields = std::move(sourceFieldsByFrequency);

    if (paramsRef.txVerticalArray.enable)
    {
        outputRef.u_VerticalArray.resize(outputRef.broadbandIntensity.size());
        for (size_t i = 0; i < outputRef.broadbandIntensity.size(); ++i)
        {
            outputRef.u_VerticalArray[i] = std::complex<float>(
                std::sqrt(std::max(outputRef.broadbandIntensity[i], 0.0f)),
                0.0f);
        }
    }

    paramsRef.freqinfo->freq = frequencies.dot(weights);
}


void bhc_interface::clearResults() // 清除结果
{
    auto &output = this->getOutput(); // 获取输出
    auto &params = this->getParams(); // 获取参数

    this->impl->OUTPUT_FIELD.ClearResults(params, output);
    this->impl->OUTPUT_RAY.ClearResults(params, output);
    this->impl->OUTPUT_ARR.ClearResults(params, output);
    this->impl->OUTPUT_EIGEN.ClearResults(params, output);
    output.u_VerticalArray.clear();
    output.txArrayElements.clear();
    output.broadbandIntensity.clear();
    output.broadbandFrequencies.clear();
    output.broadbandWeights.clear();
    output.txArrayElementsByFrequency.clear();
    output.broadbandSourceFields.clear();
    output.allReverbEventsFromTL.clear();
    output.allReverbEventsFromRay.clear();
}

void bhc_interface::runRay()
{
    // auto start = std::chrono::high_resolution_clock::now(); // 计时开始
    auto &paramsRef = this->getParams_const(); // 获取参数的常量引用
    auto &outputRef = this->getOutput();       // 获取输出的引用
    // [相对10.06] HFM任务保留future，等待后get传播异常；普通声场的任务处理流程沿用原有方式。
    std::vector<std::future<void>> hfmTasks;

    if (paramsRef.hfmReverbOutput || paramsRef.reverbRayOutput || paramsRef.reverbCompute.enableWithRay)
    {
        outputRef.allReverbEventsFromRay.clear();
        outputRef.allReverbEventsFromRay.resize(this->totalTasks);
    }

    if (threadPool)
    { // 如果有线程池
        for (size_t threadId = 0; threadId < this->NumThreads; ++threadId)
        {
            // 把任务放入线程池中
            auto task = threadPool->enqueue([this, &paramsRef, &outputRef, threadId]
                                {
                Ray2DPoint* threadRayMemStart = this->workMem_Ray + threadId * MaxN; // 当前线程的独立内存区域

                // 当前线程处理的任务 ID 满足 taskID % NumThreads == threadId
                for (size_t taskID = threadId; taskID < this->totalTasks; taskID += this->NumThreads) {
                    RunRayWorker(std::ref(paramsRef), std::ref(outputRef), taskID, threadRayMemStart);
                } });
            if (paramsRef.hfmReverbOutput) hfmTasks.push_back(std::move(task));
        }

        threadPool->wait_completion(); // 等待所有任务完成
        for (auto &task : hfmTasks) task.get(); // HFM传播失败必须传回业务层，不能写成零混响。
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
    RunBisectionArrivals(getParams_const(), getOutput());   
}

void bhc_interface::runField()  // 计算声压
{
    // auto start = std::chrono::high_resolution_clock::now(); // 计时开始
    auto &paramsRef = this->getParams_const(); // 获取参数的常量引用
    auto &outputRef = this->getOutput();       // 获取输出的引用
    std::string controlMessage;
    outputRef.allRayCollsions.clear();
    if (paramsRef.legacyRayCollisionOutput)
    {
        outputRef.allRayCollsions.resize(this->totalTasks);
    }
    // 仅组合 TL 模式按任务数分配事件容器；普通 C/I/S 不承担事件内存开销。
    if (paramsRef.reverbCompute.enableWithTL)
    {
        outputRef.allReverbEventsFromTL.clear();
        outputRef.allReverbEventsFromTL.resize(this->totalTasks);
    }
    if (threadPool) {
        // 由实际声线数量决定分块总数与本轮可用并行度，不另设单任务线程配额。
        constexpr size_t kRaysPerWork = 32;
        const auto workItems = this->totalTasks / kRaysPerWork + (this->totalTasks % kRaysPerWork != 0);
        this->NumThreads = static_cast<int>(std::min<size_t>(this->NumThreads, std::max<size_t>(1, workItems)));
        ThreadPool::TaskGroup group;
        std::vector<std::future<void>> tasks;
        tasks.reserve(this->NumThreads);
        std::exception_ptr failure;
        try {
            // 每轮至多提交一池工作项，单项只处理有限声线；下一轮排在其他请求之后。
            // 业务调用线程在池外等待，不占用求解线程等待自身子工作。
            size_t nextRay = 0;
            while (nextRay < this->totalTasks) {
                tasks.clear();
                for (size_t work = 0; work < this->NumThreads && nextRay < this->totalTasks; ++work) {
                    if (CheckFastAcousticControl(paramsRef.executionControl, controlMessage) !=
                        FastAcousticStatus::kSucceeded) {
                        break;
                    }
                    const auto begin = nextRay;
                    const auto end = begin + std::min(kRaysPerWork, this->totalTasks - begin);
                    tasks.push_back(threadPool->Enqueue(group, [&paramsRef, &outputRef, begin, end] {
                        std::string workerMessage;
                        for (size_t taskID = begin; taskID < end; ++taskID) {
                            if (CheckFastAcousticControl(paramsRef.executionControl, workerMessage) !=
                                FastAcousticStatus::kSucceeded) {
                                return;
                            }
                            FieldWorker(
                                paramsRef, outputRef, taskID, outputRef.u_AllSources, outputRef.v_AllSources,
                                outputRef.h_AllSources
                            );
                        }
                    }));
                    nextRay = end;
                }
                for (auto& task : tasks) {
                    try {
                        task.get();
                    } catch (...) {
                        if (!failure)
                            failure = std::current_exception();
                    }
                }
                group.Wait();
                if (failure || CheckFastAcousticControl(paramsRef.executionControl, controlMessage) !=
                                   FastAcousticStatus::kSucceeded) {
                    break;
                }
            }
        } catch (...) {
            failure = std::current_exception();
        }
        // 一次失败仍收集全部已接收任务；不得提早释放 this/params/output。
        for (auto& task : tasks) {
            try {
                if (task.valid())
                    task.get();
            } catch (...) {
                if (!failure)
                    failure = std::current_exception();
            }
        }
        group.Wait();
        if (failure)
            std::rethrow_exception(failure);
    } else {  // 如果没有线程池
        // 单线程模式：直接依次执行所有任务
        for (int i = 0; i < this->totalTasks; i++) {
            if (CheckFastAcousticControl(paramsRef.executionControl, controlMessage) !=
                FastAcousticStatus::kSucceeded) {
                return;
            }
            FieldWorker(
                paramsRef, outputRef, i, outputRef.u_AllSources, outputRef.v_AllSources, outputRef.h_AllSources
            );
        }
    }

    if (CheckFastAcousticControl(paramsRef.executionControl, controlMessage) != FastAcousticStatus::kSucceeded) {
        return;
    }
    impl->OUTPUT_FIELD.PostProcessTL(paramsRef, outputRef);
    CombineTxVerticalArrayPressure(paramsRef, outputRef);
    // auto end = std::chrono::high_resolution_clock::now(); // 计时结束
    // auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count(); // 计算运行时间
    // std::cout << "Total time: " << duration << " milliseconds" << std::endl;
}

void bhc_interface::runEigenRay() // 计算特征声线
{
    RunBisectionArrivals(getParams_const(), getOutput());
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
// 设置频率权重
void bhc_interface::set_frequency_weights(VectorXd weights)
{
    auto &params = this->getParams();
    impl->INPUT_FREQ.set_frequency_weights(params, weights);
}

// 设置垂直阵配置
void bhc_interface::set_TxVerticalArray(const TxVerticalArrayConfig &config)
{
    auto &params = this->getParams();
    params.txVerticalArray = config;
    if (!config.enable)
    {
        return;
    }

    const std::vector<double> depths = BuildTxArrayDepths(config);
    VectorXd sourceDepths(static_cast<Eigen::Index>(depths.size()));
    for (size_t i = 0; i < depths.size(); ++i)
    {
        sourceDepths(static_cast<Eigen::Index>(i)) = depths[i];
    }

    params.txVerticalArray.elementDepths = depths;
    this->set_Sz(sourceDepths);
}

void bhc_interface::set_TxVerticalArraySteerAngle(double steerAngleDeg)
{
    this->getParams().txVerticalArray.steerAngleDeg = steerAngleDeg;
}

void bhc_interface::recomputeTxVerticalArrayPressure()
{
    // 本函数只使用首次声场计算保留的阵元复声压重新施加幅相权值，不调用
    // runField()/runBroadbandField()，因此适合连续扫描多个束控角。
    auto &params = this->getParams_const();
    auto &output = this->getOutput();
    if (!params.txVerticalArray.enable)
    {
        throw std::runtime_error("TxVerticalArray is not enabled");
    }

    if (params.freqinfo->Nfreq > 1)
    {
        if (output.broadbandSourceFields.size() !=
            static_cast<size_t>(params.freqinfo->Nfreq))
        {
            throw std::runtime_error(
                "No cached broadband source fields. Run the broadband field calculation first.");
        }

        const size_t fieldSize =
            static_cast<size_t>(params.Pos->NRz_per_range) *
            static_cast<size_t>(params.Pos->NRr);
        std::vector<float> accumulatedIntensity(fieldSize, 0.0f);
        std::vector<std::vector<TxArrayElement>> weightsByFrequency;
        weightsByFrequency.reserve(static_cast<size_t>(params.freqinfo->Nfreq));

        for (int ifreq = 0; ifreq < params.freqinfo->Nfreq; ++ifreq)
        {
            const double frequency = params.freqinfo->freqvec(ifreq);
            const double soundSpeed = GetTxArrayReferenceSoundSpeed(params, frequency);
            std::vector<TxArrayElement> elements =
                BuildTxArrayWeights(params.txVerticalArray, frequency, soundSpeed);
            if (static_cast<int>(elements.size()) != params.Pos->NSz)
            {
                throw std::runtime_error(
                    "TxVerticalArray element count does not match source depth count");
            }

            const auto &sourceFields =
                output.broadbandSourceFields[static_cast<size_t>(ifreq)];
            if (sourceFields.size() != static_cast<size_t>(params.Pos->NSz) * fieldSize)
            {
                throw std::runtime_error("Cached broadband source field size mismatch");
            }

            for (size_t addr = 0; addr < fieldSize; ++addr)
            {
                std::complex<float> pressure(0.0f, 0.0f);
                for (int isz = 0; isz < params.Pos->NSz; ++isz)
                {
                    const auto &element = elements[static_cast<size_t>(isz)];
                    const std::complex<float> weight(
                        static_cast<float>(element.weight.real()),
                        static_cast<float>(element.weight.imag()));
                    pressure += weight * sourceFields[
                        static_cast<size_t>(isz) * fieldSize + addr];
                }
                accumulatedIntensity[addr] += static_cast<float>(
                    params.freqinfo->weights(ifreq) * std::norm(pressure));
            }
            weightsByFrequency.push_back(std::move(elements));
        }

        output.broadbandIntensity = std::move(accumulatedIntensity);
        output.txArrayElementsByFrequency = std::move(weightsByFrequency);
        output.u_VerticalArray.resize(output.broadbandIntensity.size());
        for (size_t i = 0; i < output.broadbandIntensity.size(); ++i)
        {
            output.u_VerticalArray[i] = std::complex<float>(
                std::sqrt(std::max(output.broadbandIntensity[i], 0.0f)), 0.0f);
        }
        return;
    }

    if (!output.u_AllSources)
    {
        throw std::runtime_error(
            "No cached per-source pressure field. Run the field calculation first.");
    }
    CombineTxVerticalArrayPressure(params, output);
}
// 获取垂直阵参数
TxVerticalArrayConfig bhc_interface::get_TxVerticalArray() const
{
    return this->getParams_const().txVerticalArray;
}

// 设置角度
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
    if (params.hfmReverbOutput) params.rayStorageMaxPointsPerRay = MaxN;
    params.hfmReverbOutput = false; // C++ 切换回旧模式时也关闭 HFM 专用采样/导出
    impl->INPUT_BEAM.setRunMode(params, mode); // 设置运行模式
}

void bhc_interface::set_Velocity_enable(bool is_Velocity) // 设置是否计算振速
{
    auto &params = this->getParams(); // 获取参数
    params.is_Velocity = is_Velocity; // 设置是否计算振速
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

Field_output bhc_interface::get_U_VerticalArray(bool is_deep_copy)
{
    auto &input = this->getParams();
    auto &output = this->getOutput();
    Field_output result;
    if (!input.txVerticalArray.enable || output.u_VerticalArray.empty())
    {
        return result;
    }

    result.create(
        input.freqinfo->freq,
        1,
        input.Pos->NRr,
        input.Pos->NRz_per_range,
        output.u_VerticalArray.data(),
        is_deep_copy);
    return result;
}

std::vector<float> bhc_interface::get_BroadbandIntensity() const
{
    return this->getOutput_const().broadbandIntensity;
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
    RayInfo result(output.rayInfo);         // 拷贝结果
    return output.arrInfo;
}

std::vector<AcousticFeatureRayPoint>
bhc_interface::collectAcousticFeatureRayPoints() const
{
    const auto& outputRef = this->getOutput_const();
    std::vector<AcousticFeatureRayPoint> points;
    if (outputRef.rayInfo.RayPointCount > 0)
    {
        points.reserve(static_cast<size_t>(outputRef.rayInfo.RayPointCount));
    }

    for (int i = 0; i < outputRef.rayInfo.NRays; ++i)
    {
        const auto& ray = outputRef.rayInfo.rayResult[i];
        if (ray.Ray == nullptr || ray.Nsteps <= 0)
        {
            continue;
        }

        int firstValidIndex = -1;
        int lastValidIndex = -1;
        for (int j = 0; j < ray.Nsteps; ++j)
        {
            if (!IsValidFeaturePoint(ray.Ray[j])) continue;
            if (firstValidIndex < 0) firstValidIndex = j;
            lastValidIndex = j;
        }
        if (firstValidIndex < 0) continue;

        int previousTopBounces = -1;
        int previousBottomBounces = -1;
        int previousVerticalSign = 0;
        int turnCount = 0;

        for (int j = 0; j < ray.Nsteps; ++j)
        {
            const auto& point = ray.Ray[j];
            if (!IsValidFeaturePoint(point)) continue;

            const int currentVerticalSign = FeatureSign(point.t(1));
            const bool isSurfaceBounce =
                previousTopBounces >= 0 && point.NumTopBnc > previousTopBounces;
            const bool isBottomBounce =
                previousBottomBounces >= 0 && point.NumBotBnc > previousBottomBounces;
            bool isWaterTurn = false;
            if (!isSurfaceBounce && !isBottomBounce &&
                previousVerticalSign != 0 && currentVerticalSign != 0 &&
                currentVerticalSign != previousVerticalSign)
            {
                isWaterTurn = true;
                ++turnCount;
            }

            AcousticFeatureRayPoint out;
            out.ray_id = i;
            out.step_index = j;
            out.launch_angle_deg = ray.SrcDeclAngle;
            out.event_type = FeatureEventName(
                j == firstValidIndex,
                j == lastValidIndex,
                isSurfaceBounce,
                isBottomBounce,
                isWaterTurn);
            out.range_km = point.x(0) / 1000.0;
            out.depth_m = point.x(1);
            out.tangent_r = point.t(0);
            out.tangent_z = point.t(1);
            out.ray_angle_deg =
                std::atan2(point.t(1), point.t(0)) * kFeatureRadToDeg;
            out.vertical_direction = currentVerticalSign;
            out.top_bounces = point.NumTopBnc;
            out.bottom_bounces = point.NumBotBnc;
            out.turn_count = turnCount;
            out.is_water_turn = isWaterTurn ? 1 : 0;
            out.amp = point.Amp;
            out.q_r = point.q(0);
            out.q_z = point.q(1);
            points.push_back(out);

            previousTopBounces = point.NumTopBnc;
            previousBottomBounces = point.NumBotBnc;
            if (currentVerticalSign != 0)
            {
                previousVerticalSign = currentVerticalSign;
            }
        }
    }
    return points;
}

FastHighValueRangeReport bhc_interface::calculateFastHighValueRangeReport(
    double targetDepthM,
    AnalyzerOptions options) const
{
    options.enable_waveguide_analysis = false;
    const auto crossings = CollectFastTargetDepthCrossings(
        this->getOutput_const().rayInfo,
        targetDepthM,
        this->getParams_const());
    return analyze_fast_high_value_crossings(
        crossings.crossings,
        targetDepthM,
        options.maximum_range_km > 0.0
            ? options.maximum_range_km
            : crossings.max_range_km,
        options,
        "bellhop_memory_target_crossings");
}

FastHighValueRangeVectors bhc_interface::calculateFastHighValueRanges(
    double targetDepthM,
    double ampThreshold,
    AnalyzerOptions options) const
{
    if (!std::isfinite(ampThreshold) || ampThreshold < 0.0 ||
        ampThreshold > 1.0)
    {
        throw std::invalid_argument(
            "Fast high-value normalized amp threshold must be within [0, 1]");
    }

    options.bottom_bounce_amp_thresholds = {ampThreshold};
    return make_fast_high_value_range_vectors(
        calculateFastHighValueRangeReport(targetDepthM, std::move(options)),
        ampThreshold);
}

void bhc_interface::exportFastHighValueRangeJson(
    const std::string& outputPath,
    double targetDepthM,
    AnalyzerOptions options) const
{
    std::ofstream file(outputPath);
    if (!file.is_open())
    {
        throw std::runtime_error(
            "Cannot open fast high-value range JSON: " + outputPath);
    }
    file << fast_high_value_report_to_json(
        calculateFastHighValueRangeReport(targetDepthM, options));
}

void bhc_interface::export_lightweight_ray(
    std::string filename, std::string cnt_str) const
{
    const auto& rayInfo = this->getOutput_const().rayInfo;
    const std::string outputPath = filename + "_ResRay_" + cnt_str + ".txt";
    std::ofstream file(outputPath);
    if (!file.is_open())
    {
        throw std::runtime_error(
            "Cannot open lightweight ray output: " + outputPath);
    }

    const int centerIndex = rayInfo.NRays / 2;
    for (int i = 0; i < rayInfo.NRays; ++i)
    {
        const auto& ray = rayInfo.rayResult[i];
        if (ray.Ray == nullptr || ray.Nsteps <= 0) continue;
        int currentSegmentType = -1;
        for (int j = 0; j < ray.Nsteps; ++j)
        {
            const auto& point = ray.Ray[j];
            if (!std::isfinite(point.x(0)) || !std::isfinite(point.x(1)) ||
                point.x(0) < 0.0 || point.x(1) < 0.0 || point.x(0) > 1.0e7)
            {
                continue;
            }
            // 三目运算符判断，1.海底海面反射次数都为0则输出0；2.海底反射次数小于3则输出1；否则输出2；
            const int segmentType = point.NumTopBnc == 0 && point.NumBotBnc == 0 ? 0 : (point.NumBotBnc < 3 ? 1:2);
            if(segmentType != currentSegmentType)
            {
                if(currentSegmentType >= 0)
                {
                    file << ";\n";
                }
                file << i - centerIndex << ' '<< segmentType << "\n";
                currentSegmentType = segmentType;
            }
            file << std::fixed << std::setprecision(4)
                 << point.x(0) / 1000.0 << ' ' << point.x(1) << '\n';
        }
        if(currentSegmentType >= 0 )
        {
            file << ";\n";
        }
    }
}

// 输出
void bhc_interface::export_result(std::string filename,std::string cnt_str,int mode) // 导出结果到文件
{
    auto &input = this->getParams_const(); // 获取输入
    auto &beam = input.Beam;               // 获取射线参数
    if (input.hfmReverbOutput) {
        if (input.hfmEvents.outputEventCsv) this->export_reverb_events_with_ray(filename, cnt_str);
        return;
    }
    if (input.lightweightRayOutput)
    {
        this->export_lightweight_ray(filename, cnt_str);
        return;
    }

    if (beam->RunType == Run_Mode::MODE_EA_EigenRay_Arrivals) {
        export_Arrivals(filename);
        export_eigenray(filename);
    }
    else if (is_MODE_Arrivals(*beam))
    {
        // std::string filename_arr = "/root/resources/algorithms/Acoustics_RayCal/tqr.txt";
        this->export_Arrivals(filename); // 导出到文件
    }
    else if (is_MODE_Coherent(*beam) || is_MODE_Incoherent(*beam) || is_MODE_SemiCoherent(*beam))
    {
        // this->export_tlt(filename);     // 导出传播损失
        //this->export_Pressure2shd(filename);// 导出shd文件

        if (input.is_Velocity)
        {
            // std::string filename_V = filename + "_V.bin";
            // std::string filename_H = filename + "_H.bin";
            // this->export_Horizontal_Velocity(filename_H); // 导出水平振速
            // this->export_Vertical_Velocity(filename_V);   // 导出垂直振速
            this->export_Pressure(filename);  // 导出声压场数据 
        }
        else{
            this->export_tlt(filename,cnt_str);     // 导出传播损失
            // outtlarray = &(*this->output->u_AllSources);
        }
        // 先完整保留旧 C/I/S 的 TL/复声压输出，再追加同一次追迹得到的事件 CSV。
        // 这里不调用混响模型，也不会生成 ReverbRange/RL 文件。
        if (input.combinedTLReverbOutput)
        {
            this->export_reverb_events_with_tl(filename, cnt_str);
        }
    }
    else if (is_MODE_Ray(*beam))
    {
        if (input.reverbRayOutput)
        {
            this->export_reverb_events_with_ray(filename, cnt_str);
            return;
        }
        switch (mode)
        {
            case 0:
                this->export_ray(filename,cnt_str); // 导出声线数据
                break;
            case 1:
                this->export_ray_hjq(filename,cnt_str); // 导出会聚区声线数据
                break;
            case 2:
                this->export_ray_RL(filename,cnt_str); // 导出混响声线数据
                break;
            case 3:
                this->export_ray_arrout(filename,cnt_str); // 导出到达结构声线数据
                break;
            default:
                this->export_ray(filename,cnt_str); // 导出声线数据
                break;
        }
    }
    else if (is_MODE_EigenRay(*beam))
    {
        export_eigenray(filename + "_Res_arr_Ray.txt"); 
    }
}

void bhc_interface::export_reverb_events_with_ray(
    std::string filename, std::string cnt_str) const
{
    WriteReverbEventCsv(
        filename + "_ReverbEvents_Ray_" + cnt_str + ".csv",
        this->getOutput_const().allReverbEventsFromRay,
        this->getParams_const().hfmReverbOutput);
}

void bhc_interface::export_reverb_events_with_tl(
    std::string filename, std::string cnt_str) const
{
    WriteReverbEventCsv(
        filename + "_ReverbEvents_TL_" + cnt_str + ".csv",
        this->getOutput_const().allReverbEventsFromTL);
}

//声明传播损失输出数据
void bhc_interface::export_tlt(std::string filename, std::string cnt_str) // 导出声压场数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 普通传播损失和新版ReverbRayEvent链不生成旧碰撞矩阵，也不应创建空的
    // Need_ResRL文件。只有显式开启legacyRayCollisionOutput时才保留旧行为。
    if (!input.legacyRayCollisionOutput || output.allRayCollsions.empty())
    {
        return;
    }
    // 导出声线数据
    std::string filename_ray =  "Need_ResRL_"+ cnt_str + ".txt";
    std::ofstream file_ray(filename_ray);
    if (!file_ray.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename_ray << std::endl;
        // exit(1);
    }
    // 写入碰撞次数和两个坐标
    for (int rayID = 0; rayID < output.allRayCollsions.size(); rayID++)
    {
        auto &ray = output.allRayCollsions[rayID];
        file_ray << '+' << output.allRayCollsions.size() << '\n';
        for (const auto &col : ray)
        {
            if(col.z1 < 1 || col.x1 < 1) continue;
            file_ray << col.NumBotBnc+1 <<" "<< col.x1 << "," << col.z1 <<" "<< col.x2 << "," << col.z2 <<  "\n";
        }
    }
    // std::string filename_TL = filename + ".txt";
    // std::ofstream file(filename_TL);
    // if (!file.is_open())
    // {
    //     // 处理文件打开失败的情况
    //     std::cerr << "无法打开文件: " << filename_TL << std::endl;
    //     return;
    // }
    // // 遍历所有位置并写入声压值的实部和虚部
    // for (int isz = 0; isz < input.Pos->NSz; ++isz)
    // {
    //     for (int irz = 0; irz < input.Pos->NRz_per_range; ++irz)
    //     {
    //         for (int ir = 0; ir < input.Pos->NRr; ++ir)
    //         {
    //             std::complex<float> &P = output.u_AllSources[GetFieldAddr(isz, irz, ir, input.Pos)];
    //             // 计算传播损失
    //             float pressureMag = std::abs(P);  //对复数取绝对值
    //             float TL;
    //             if (std::isnan(pressureMag) || std::isinf(pressureMag)) {
    //             TL = 1e-6;                   // 判断如果存在nan或者inf则改为1e-6
    //         }
    //         if(pressureMag < 1e-7){
    //            TL=1e-7;                    // 判断小于1e-7，则等于1e-7
    //         }
    //         else {
    //           TL = pressureMag;         
    //         }
    //         float tlt = -20.0 * log10(TL); //-20lg计算TL 
    //         file << tlt;
    //         if (ir < input.Pos->NRr - 1)
    //         file << ",";
    //         }
    //         file << "\n";
    //     }
    // }
    // file.close();
}
void bhc_interface::export_eigenray(std::string filename)
{
    std::string filename_ray = filename + "_Res_arr_Ray"+ ".txt";
    const auto *eigenRayInfoPtr = this->getOutput_const().eigenInfo.eigenRayInfo;
    const RayInfo emptyEigenRayInfo;
    const RayInfo &eigenRayInfo = eigenRayInfoPtr ? *eigenRayInfoPtr : emptyEigenRayInfo;
    std::ofstream file(filename_ray);
    if (!file.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename_ray << std::endl;
        // exit(1);
    }
    for (int i = 0; i < eigenRayInfo.NRays; ++i)
    {
        const auto &ray = eigenRayInfo.rayResult[i];
        if (!ray.Ray || ray.Nsteps <= 0)
        {
            continue;
        }

        const auto &last = ray.Ray[ray.Nsteps - 1];
        file << i << " "<< 0 <<'\n';
        for (int j = 0; j < ray.Nsteps; ++j)
        {
            if(ray.Ray[j].x.x() < 0 || ray.Ray[j].x.y() < 0 || ray.Ray[j].x.x() > 1e7)
            {
                continue;
            }
            else
            {
                file << std::fixed << std::setprecision(4) 
                << ray.Ray[j].x.x()/1000 << "," << ray.Ray[j].x.y() << '\n';
            }
        }
        file << ";" << '\n';
    }
    return;
}

void bhc_interface::export_ray(std::string filename,std::string cnt_str) // 导出声线数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 导出声线数据
    std::string filename_ray = filename + "_ResRay_"+ cnt_str + ".txt";
    std::string filename_ray_3D = filename + "_3dRayDisPlay_"+ cnt_str + ".txt";
    std::ofstream file_ray_3D(filename_ray_3D);
    std::ofstream file_ray(filename_ray);
    if (!file_ray.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename << std::endl;
        // exit(1);
    }
    for (int i = 0; i < output.rayInfo.NRays; i++)
    {
        auto &ray = output.rayInfo.rayResult[i];
        file_ray_3D << 0000000000 << '\n';
        int symbol = 0;
        for (int j = 0; j < ray.Nsteps; j += 4)
        {
            const auto &point = ray.Ray[j];
            if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7)
            {
                continue;
            }
            else
            {
                file_ray_3D << std::fixed << std::setprecision(4)
                << point.x(0)<< " " << point.x(1) << std::endl;
            }
            // 直达声声线
            if(ray.Ray[j].NumTopBnc == 0 && ray.Ray[j].NumBotBnc == 0)
            {
                if(symbol == 0) 
                {
                    file_ray << i - 90 <<" "<< 0 <<'\n';
                }
                symbol = 1;
                if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7)
                {
                    continue;
                }
                else
                {
                    file_ray << std::fixed << std::setprecision(4)
                    << point.x(0)/1000<< " " << point.x(1) << std::endl;
                }
            }
            else if((ray.Ray[j].NumTopBnc > 0 || ray.Ray[j].NumBotBnc > 0) && ray.Ray[j].NumBotBnc < 3)
            {
                if(symbol == 1)
                {
                    file_ray << ";"<<'\n';                // 分号是声线的分隔符
                    file_ray << i - 90 <<" "<< 1 <<'\n'; 
                }
                symbol = 2;
                if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7)
                {
                    continue;
                }
                else
                {
                    file_ray << std::fixed << std::setprecision(4)
                    << point.x(0)/1000<< " " << point.x(1) << std::endl;
                }
            }
            else 
            {
                if(symbol == 2)
                {
                    file_ray << ";"<<'\n';                // 这里对的接口是有一个分号的
                    file_ray << i - 90 <<" "<< 2 <<'\n';
                }
                symbol = 3;
                if(point.x(0) < 0|| point.x(1)<0 || point.x(0) > 1e7)
                {
                    continue;
                }
                else
                {
                    file_ray << std::fixed << std::setprecision(4)
                    << point.x(0)/1000<< " " << point.x(1) << std::endl;
                }
            }
        }
        file_ray << ";"<<'\n';
    }
    file_ray.close();
    file_ray_3D.close();
}

void bhc_interface::export_ray_arrout(std::string filename,std::string cnt_str) // 导出声线数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 导出声线数据
    std::string filename_ray = filename + "_ResRay_"+ cnt_str + ".txt";
    std::ofstream file_ray(filename_ray);
    if (!file_ray.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename << std::endl;
        // exit(1);
    }
    for (int i = 0; i < output.rayInfo.NRays; i++)
    {
        auto &ray = output.rayInfo.rayResult[i];
        int half_Nstep = int(0.5 * double(ray.Nsteps));
        int pasthalf_Nstep = int(0.75 * double(ray.Nsteps));
        // 直达声声线
        if(ray.Ray[ray.Nsteps - 1].NumTopBnc == 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc == 0)
        { 
            file_ray << i <<" "<< 0 <<'\n';
            for (int j = 0; j < ray.Nsteps; j++)
            {
                const auto &point = ray.Ray[j];
                if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7){
                    continue;
                }
                else{
                    file_ray << std::fixed << std::setprecision(4)
                    << point.x(0)/1000<< " " << point.x(1) << std::endl;
                }
            }
            file_ray << ";"<<'\n';                // 这里对的接口是有一个分号的
        }
        if(ray.Ray[ray.Nsteps - 1].NumTopBnc > 0 && ray.Ray[ray.Nsteps - 1].NumBotBnc >= 0)
        {
            // 低次海底反射声
            if(ray.Ray[ray.Nsteps - 1].NumBotBnc <= 5 ||  (ray.Ray[half_Nstep].NumBotBnc ==0 && ray.Ray[half_Nstep].NumTopBnc == 0) )
            {
                file_ray << i <<" "<< 1 <<'\n'; 
                for (int j = 0; j < ray.Nsteps; j++)
                {
                    const auto &point = ray.Ray[j];
                    if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7)
                    {
                        continue;
                    }
                    else
                    {
                        file_ray << std::fixed << std::setprecision(4)
                        << point.x(0)/1000<< " " << point.x(1) << std::endl;
                    }
                }
                file_ray << ";"<<'\n';
            }
            else if(i%2 == 0)
            {
                file_ray << i <<" "<< 2 <<'\n';
                for (int j = 0; j < ray.Nsteps; j++)
                {
                    const auto &point = ray.Ray[j];
                    if(point.x(0) < 0|| point.x(1)<0 || point.x(0) > 1e7){
                        continue;
                    }
                    else{
                        file_ray << std::fixed << std::setprecision(4)
                        << point.x(0)/1000<< " " << point.x(1) << std::endl;
                    }
                }
                file_ray << ";"<<'\n';
            }
            else
            {
                continue;
            }
        }
    }
    file_ray.close();
}

void bhc_interface::export_ray_hjq(std::string filename,std::string cnt_str) // 导出声线数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 导出声线数据
    std::string filename_ray = filename + "_ResRay_"+ cnt_str + ".txt";   // 给会聚区函数的直达声声线
    std::ofstream file_ray(filename_ray);
    std::string filename_ray_2 = filename + "_ResRay2_"+ cnt_str + ".txt"; // 给会聚区函数的一次海底反射声线
    std::ofstream file_ray_2(filename_ray_2);
    std::string filename_ray_3 = filename + "_ResRay3_"+ cnt_str + ".txt"; // 输出的会聚区声线
    std::ofstream file_ray_3(filename_ray_3);
    if (!file_ray.is_open()|| !file_ray_2.is_open()|| !file_ray_3.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename << std::endl;
        // exit(1);
    }
    std::vector<uint32_t>index;
    bool is_index = 0;
    std::vector<uint32_t>index_2;
    bool is_index_2 = 0;
    // 直达声文件写入给会聚区
    for (int i = 0; i < output.rayInfo.NRays; i++)
    {
        is_index_2 = 0;
        auto &ray = output.rayInfo.rayResult[i];
        file_ray << '+' << output.rayInfo.NRays << '\n';
        for (int j = 0; j < ray.Nsteps; j++)
        {
            const auto &point = ray.Ray[j];
            if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7 ){
                continue;
            }
            else{
                if(ray.Ray[j].NumBotBnc >0 || ray.Ray[j].NumTopBnc >0) break;
                file_ray << std::fixed << std::setprecision(4)
                << point.x(0)/1000<< "," << point.x(1) << std::endl;
                if(point.x(0)/1000 > 50)is_index_2 = 1;
            }
        }
        if(is_index_2 == 1) index_2.push_back(i);     
    }
        // 2会聚区文件输出 
        //  反弹区声线写入给会聚区
        for (int i = 0; i < output.rayInfo.NRays; i++)
        {
            is_index = 0;
            auto &ray = output.rayInfo.rayResult[i];
            file_ray_2 << '+' << output.rayInfo.NRays << '\n';
            for (int j = 0; j < ray.Nsteps; j++)
            {
                const auto &point = ray.Ray[j];
                if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7 ){
                    continue;
                }
                else
                {
                    if(ray.Ray[j].NumBotBnc == 0 ) continue;
                    if(ray.Ray[j].NumBotBnc > 1) break;
                    file_ray_2 << std::fixed << std::setprecision(4)<< point.x(0)/1000<< "," << point.x(1) << std::endl;
                    is_index = 1;
                }
            }  
            if(is_index == 1) index.push_back(i);
        }
    if (filename.find("_AreaP_") == std::string ::npos)
    {
        // 3输出文件输出 
        // 写一次反弹文件给输出文件
        int count = 0;
        for(const auto &idx:index)
        {
            auto &ray = output.rayInfo.rayResult[idx];
            file_ray_3 << idx <<" "<< 1 << '\n';
            const auto &point2 = ray.Ray[ray.Nsteps-1];
            if(point2.x(0)/1000 > 35)
            {
                for (int j = 0; j < ray.Nsteps; j+=4)
                {
                    const auto &point = ray.Ray[j];
                    if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7 ){
                        continue;
                    }
                    else{
                        if(ray.Ray[j].NumBotBnc >1) break;
                        file_ray_3 << std::fixed << std::setprecision(4)
                        << point.x(0)/1000<< " " << point.x(1) << std::endl;
                    }
                }
            }
            else
            {
                if(count % 5 == 0)
                {
                    for (int j = 0; j < ray.Nsteps; j+=4)
                    {
                        const auto &point = ray.Ray[j];
                        if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7 ){
                            continue;
                        }
                        else{
                            if(ray.Ray[j].NumBotBnc >1) break;
                            file_ray_3 << std::fixed << std::setprecision(4)
                            << point.x(0)/1000<< " " << point.x(1) << std::endl;
                        }
                    }
                }
            }
            file_ray_3 << ";"<<'\n';  
            count++;           
        }
        // 写直达声声线给输出文件
        for(const auto &idx:index_2)
        {
            auto &ray = output.rayInfo.rayResult[idx];
            file_ray_3 << idx <<" "<< 0 << '\n';
            for (int j = 0; j < ray.Nsteps; j+=4)
            {
                const auto &point = ray.Ray[j];
                if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7 ){
                    continue;
                }
                else{
                    if(ray.Ray[j].NumBotBnc >0 ||ray.Ray[j].NumTopBnc >0) break;
                    file_ray_3 << std::fixed << std::setprecision(4)
                    << point.x(0)/1000<< " " << point.x(1) << std::endl;
                }
            }
            file_ray_3 << ";"<<'\n';             
        }
    }
    else
    {
        // 如果包含 _AreaP_（确定为面分析），则跳过
    }
    file_ray.close();
    file_ray_2.close();
    file_ray_3.close();
    index.clear();
    index_2.clear();
}

void bhc_interface::export_ray_RL(std::string filename,std::string cnt_str) // 导出混响声线数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 导出声线数据
    std::string filename_ray = filename + "_ResRL_"+ cnt_str + ".txt";
    std::ofstream file_ray(filename_ray);
    if (!file_ray.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename << std::endl;
        // exit(1);
    }
    // 写入碰撞次数和两个坐标
    int last_NumBotBnc = 0;
    for (int i = 0; i < output.rayInfo.NRays; i++)
    {
        auto &ray = output.rayInfo.rayResult[i];
        file_ray << '+' << output.rayInfo.NRays << '\n';
        for (int j = 2; j < ray.Nsteps; j++)
        {
            const auto &point = ray.Ray[j-1];
            const auto &point_2 = ray.Ray[j-2];
            if(abs(last_NumBotBnc -ray.Ray[j].NumBotBnc)> 1e-5 && point.x(0) > 0 ){
                file_ray << ray.Ray[j].NumBotBnc << " ";
                file_ray << std::fixed << std::setprecision(4) << point.x(0)<< "," << point.x(1) << " ";
                file_ray << std::fixed << std::setprecision(4) << point_2.x(0)<< "," << point_2.x(1) << std::endl;
            }
                last_NumBotBnc = ray.Ray[j].NumBotBnc;
        }
        last_NumBotBnc = 0;
    }
    file_ray.close();
    //    // 导出声线传播时间变量
    // std::string filename_ray_2 = filename + "_tqr_"+ cnt_str + ".txt";
    // std::ofstream file_ray_2(filename_ray_2);
    // if (!file_ray_2.is_open())
    // {
    //     std::cerr << "Error: Failed to open file " << filename << std::endl;
    //     exit(1);
    // }
    // // 写入碰撞次数和两个坐标
    // for (int i = 0; i < output.rayInfo.NRays; i++)
    // {
    //     auto &ray = output.rayInfo.rayResult[i];
    //     file_ray_2 << '+' << output.rayInfo.NRays << '\n';
    //     for (int j = 2; j < ray.Nsteps; j++)
    //     {
    //         const auto &point = ray.Ray[j-1];
    //         const auto &point_2 = ray.Ray[j-2];
    //         if(abs(last_NumBotBnc -ray.Ray[j].NumBotBnc)> 1e-5 && point.x(0) > 0 ){
    //             file_ray_2 << ray.Ray[j].NumBotBnc << " ";
    //             file_ray_2 << ray.Ray[j].tau.real() << " ";
    //             file_ray_2 << std::fixed << std::setprecision(4) << point.x(0)<< "," << point.x(1) << " ";
    //             file_ray_2 << std::fixed << std::setprecision(4) << point_2.x(0)<< "," << point_2.x(1) << std::endl;
    //         }
    //             last_NumBotBnc = ray.Ray[j].NumBotBnc;
    //     }
    //     last_NumBotBnc = 0;
    // }
    // file_ray_2.close();
    // auto &output = this->getOutput();
    // std::string filename_bin = filename + "_ResRL_" + cnt_str + ".bin";
    // std::ofstream file_ray(filename_bin, std::ios::binary);
    // if (!file_ray.is_open()) {
    //     std::cerr << "Error: Failed to open file " << filename_bin << std::endl;
    //     return;
    // }
    // int NRays = output.rayInfo.NRays;
    // file_ray.write(reinterpret_cast<const char*>(&NRays), sizeof(int));
    // for (int i = 0; i < NRays; i++)
    // {
    //     auto &ray = output.rayInfo.rayResult[i];
    //     int last_NumBotBnc = 0;
    //     // 先统计有效碰撞点数量
    //     int nCollisions = 0;
    //     for (int j = 2; j < ray.Nsteps; j++)
    //     {
    //         if (std::abs(last_NumBotBnc - ray.Ray[j].NumBotBnc) > 1e-5 && ray.Ray[j-1].x(0) > 0)
    //             nCollisions++;
    //         last_NumBotBnc = ray.Ray[j].NumBotBnc;
    //     }
    //     file_ray.write(reinterpret_cast<const char*>(&nCollisions), sizeof(int));
    //     last_NumBotBnc = 0;
    //     for (int j = 2; j < ray.Nsteps; j++)
    //     {
    //         const auto &point = ray.Ray[j-1];
    //         const auto &point_2 = ray.Ray[j-2];
    //         if (std::abs(last_NumBotBnc - ray.Ray[j].NumBotBnc) > 1e-5 && point.x(0) > 0)
    //         {
    //             int NumBotBnc = ray.Ray[j].NumBotBnc;
    //             double x1 = point.x(0), z1 = point.x(1);
    //             double x2 = point_2.x(0), z2 = point_2.x(1);
    //             file_ray.write(reinterpret_cast<const char*>(&NumBotBnc), sizeof(int));
    //             file_ray.write(reinterpret_cast<const char*>(&x1), sizeof(double));
    //             file_ray.write(reinterpret_cast<const char*>(&z1), sizeof(double));
    //             file_ray.write(reinterpret_cast<const char*>(&x2), sizeof(double));
    //             file_ray.write(reinterpret_cast<const char*>(&z2), sizeof(double));
    //             last_NumBotBnc = ray.Ray[j].NumBotBnc;
    //         }
    //     }
    // }
    // file_ray.close();
}

void bhc_interface::export_ray_arr(std::string filename,std::string cnt_str,std::vector<double>targets) // 导出声线数据
{
    auto &output = this->getOutput(); // 获取输出
    auto &input = this->getParams();  // 获取输入
    // 导出声线数据
    std::string filename_ray = filename + "_Res_arr_Ray"+ ".txt";
    std::ofstream file_ray(filename_ray);
    if (!file_ray.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename_ray << std::endl;
        // exit(1);
    }
    std::vector<int>index;
    std::vector<int>index2;
    VectorXd Angle_input =this->get_Angles();
    double theta_max =Angle_input[output.rayInfo.NRays-1];
    double theta_min =Angle_input[0];
    double step =(theta_max-theta_min)/(output.rayInfo.NRays-1);
    for (double t:targets)
    {
        int idx =static_cast<int>(std::round((t-theta_min)/step));
        idx =std::max(0,std::min(idx,output.rayInfo.NRays-1));
        index.push_back(idx);
    } 
    VectorXd Pos_RZ =this->get_Rz();
    VectorXd Pos_Rr =this->get_Rr();
    double Pos_r = Pos_Rr[0];
    double Pos_z = Pos_RZ[0];
    // std::cout << "水平接收器位置" << Pos_r << std::endl;
    //  std::cout << "深度接收器位置" << Pos_z << std::endl;
    for (int i = 0; i < index.size(); i++)
    {
        int ray_i = index[i];
        auto &ray = output.rayInfo.rayResult[ray_i];
        const auto &point2 = ray.Ray[ray.Nsteps-1];
        if(std::abs( point2.x(1)-Pos_z) >1000)continue;
        index2.push_back(ray_i);
    }

    int mod =1;
    if(index2.size() >= 3)
    {
        mod = index2.size()/3;
    }
    for (int i = 0; i < index2.size(); i+=mod)
    {
        int ray_i = index2[i];
        auto &ray = output.rayInfo.rayResult[ray_i];
        file_ray << i <<" "<< 0 << '\n';
        for (int j = 0; j < ray.Nsteps; j++)
        {
            // const auto &point2 = ray.Ray[ray.Nsteps-1];
            const auto &point = ray.Ray[j];
            // if(std::abs( point2.x(1)-Pos_z) >1000)continue;
            if(point.x(0) < 0 || point.x(1) < 0 || point.x(0) > 1e7 )continue;
            file_ray << std::fixed << std::setprecision(4)
            << point.x(0)/1000<< " " << point.x(1) << std::endl;
        }
        file_ray << ";" << '\n';
    }
        index.clear();
        index2.clear();
        file_ray.close();
}

void bhc_interface::export_TxArrayWeights(std::string filename) const
{
    const auto &output = this->getOutput_const();
    const auto &input = this->getParams_const();
    std::ofstream file(filename);
    if (!file.is_open())
    {
        throw std::runtime_error(
            "Cannot open TxVerticalArray weight file: " + filename);
    }

    file << std::setprecision(12);
    file << "frequencyHz,soundSpeed,index,depth,amplitude,phaseRad,"
            "phaseDeg,weightReal,weightImag\n";
    if (!output.txArrayElementsByFrequency.empty())
    {
        for (size_t ifreq = 0;
             ifreq < output.txArrayElementsByFrequency.size();
             ++ifreq)
        {
            const auto &elements = output.txArrayElementsByFrequency[ifreq];
            for (size_t i = 0; i < elements.size(); ++i)
            {
                const auto &element = elements[i];
                file << output.broadbandFrequencies.at(ifreq) << ','
                     << element.soundSpeed << ','
                     << i << ','
                     << element.depth << ','
                     << element.amplitude << ','
                     << element.phaseRad << ','
                     << element.phaseRad * RadDeg << ','
                     << element.weight.real() << ','
                     << element.weight.imag() << '\n';
            }
        }
        return;
    }

    for (size_t i = 0; i < output.txArrayElements.size(); ++i)
    {
        const auto &element = output.txArrayElements[i];
        file << input.freqinfo->freq << ','
             << element.soundSpeed << ','
             << i << ','
             << element.depth << ','
             << element.amplitude << ','
             << element.phaseRad << ','
             << element.phaseRad * RadDeg << ','
             << element.weight.real() << ','
             << element.weight.imag() << '\n';
    }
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
    std::string filename_arrout = filename + "_Arrout"+ ".txt";
    const auto &arrinfo = this->getOutput_const().arrInfo; // 获取输出
    const auto &input = this->getParams_const();           // 获取输入
    const auto &pos = input.Pos;                           // 获取位置信息
    std::ofstream Arroutfile(filename_arrout);
    if (!Arroutfile.is_open())
    {
        std::cerr << "Error: Failed to open file " << filename_arrout << std::endl;
        // exit(1);
    }
    int mod =1;int Nt =0;
    // 设置输出格式：宽度为10，右对齐
    for (int32_t isz = 0; isz < pos->NSz; ++isz)
    {
        for (int32_t iz = 0; iz < pos->NRz_per_range; ++iz)
        {
            for (int32_t ir = 0; ir < pos->NRr; ++ir)
            {
                size_t base = GetFieldAddr(isz, iz, ir, pos);
                int32_t narr = arrinfo.NArr[base];
                mod = std::floor(narr/1);
                Arrival *arr = &arrinfo.Arr[base * arrinfo.MaxNArr];
                double min_delay =arr->delay.real();
                for (size_t i = 0; i < narr; i++)
                {
                    Arrival *arr = &arrinfo.Arr[base * arrinfo.MaxNArr + i];
                    min_delay = std::min(min_delay, arr->delay.real());
                }
                
                for (int32_t iArr = 0; iArr < narr; ++iArr)
                {
                    Arrival *arr = &arrinfo.Arr[base * arrinfo.MaxNArr + iArr];
                    Arroutfile << arr->SrcDeclAngle << " ";
                    Arroutfile << arr->RcvrDeclAngle << " ";
                    Arroutfile << arr->delay.real() << " ";
                    Arroutfile << arr->NBotBnc << " ";
                    double APdiffer = arr->delay.real() *1.5-min_delay*1.5;
                    if(APdiffer < 1e-9) APdiffer = 0;
                    Arroutfile << APdiffer <<  '\n';
                }
            }
        }
    }
    Arroutfile.close();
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

    from_json_value(in);
}

// [相对10.06] from_json在读取文件后委托此函数；测试可直接传对象，当前混响业务仍使用文件配置。
void bhc_interface::from_json_value(const bhc_json &in)
{
    if (!in.is_object()) throw std::invalid_argument("Bellhop environment must be a JSON object");

    // 解析线程数
    if (in.contains("NumThreads"))
    {
        this->setNumThreads(in["NumThreads"].get<int>());
    }

    // 解析频率点
    if (in.contains("freq"))
    {
        if (in["freq"].is_number())
        {
            this->set_Freq(in["freq"].get<double>());
        }
        else if (in["freq"].is_array())
        {
            const std::vector<double> frequencyValues =
                in["freq"].get<std::vector<double>>();
            VectorXd frequencies(
                static_cast<Eigen::Index>(frequencyValues.size()));
            for (size_t i = 0; i < frequencyValues.size(); ++i)
            {
                frequencies(static_cast<Eigen::Index>(i)) =
                    frequencyValues[i];
            }
            this->set_freqvec(frequencies);
        }
    }

    if (in.contains("FrequencyWeights"))
    {
        const std::vector<double> weightValues =
            in["FrequencyWeights"].get<std::vector<double>>();
        VectorXd weights(static_cast<Eigen::Index>(weightValues.size()));
        for (size_t i = 0; i < weightValues.size(); ++i)
        {
            weights(static_cast<Eigen::Index>(i)) = weightValues[i];
        }
        this->set_frequency_weights(weights);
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
    json_to_tx_vertical_array(in);
    json_to_rough_surface_loss(in);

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
        in["Boudnary"]["Surface"]["type"] = "rigid";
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
        in["Boudnary"]["Bottom"]["type"] = "rigid";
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
        else if (InputType[0] == 'L'){
            if(InputType[1] == 'L')
            {
                in["Boudnary"]["Bottom"]["InputType"] = "LinearLong";
            }
            else
            {
                in["Boudnary"]["Bottom"]["InputType"] = "Linear";
            }
        }
        else {
            in["Boudnary"]["Bottom"]["InputType"] = "None";
        }
        std::vector<double> Ranges, Depths,alphaRs, alphaIs, rhos, betaRs, betaIs;
        double Range, Depth, alphaR, alphaI, rho, betaR, betaI;
        btyFile >> Npts;
        std::getline(btyFile, line, '\n');
        if( InputType[0] == 'L' && InputType[1] == 'L')
        {
            for (int i = 0; i < Npts; i++){
                btyFile >> Range >> Depth >> alphaR >> betaR >>  rho >> alphaI >> betaI;
                Ranges.push_back(Range * 1e3);
                Depths.push_back(Depth);
                alphaRs.push_back(alphaR);
                alphaIs.push_back(alphaI);
                rhos.push_back(rho);
                betaRs.push_back(betaR);
                betaIs.push_back(betaI);
            }
            in["Boudnary"]["Bottom"]["Shape"]["Distance"] = Ranges;
            in["Boudnary"]["Bottom"]["Shape"]["Depth"] = Depths;
            in["Boudnary"]["Bottom"]["Geo"]["AlphaR"] = alphaRs;
            in["Boudnary"]["Bottom"]["Geo"]["AlphaI"] = alphaIs;
            in["Boudnary"]["Bottom"]["Geo"]["Density"] = rhos;
            in["Boudnary"]["Bottom"]["Geo"]["BetaR"] = betaRs;
            in["Boudnary"]["Bottom"]["Geo"]["BetaI"] = betaIs;
        }
        else
        {
            for (int i = 0; i < Npts; i++){
                btyFile >> Range >> Depth;
                Ranges.push_back(Range * 1e3);
                Depths.push_back(Depth);
            }
            in["Boudnary"]["Bottom"]["Shape"]["Distance"] = Ranges;
            in["Boudnary"]["Bottom"]["Shape"]["Depth"] = Depths;
        }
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
        ranges.push_back(recvRangeStart*1e3);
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
    json_to_rough_surface_loss(in);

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
    tx_vertical_array_to_json(out);
    rough_surface_loss_to_json(out);

    // 完善所有接口

    std::ofstream file(jsonPath); // 打开文件流
    if (file.is_open())
    {
        file << out.dump(4); // 写入
        file.close();        // 关闭文件流
    }
}
