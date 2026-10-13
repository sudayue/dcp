#include "FastAcoustic.h"
#include "LocalTLModel.h"
#include "bhc_interface.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
// [相对10.06] 读取生成的运行配置并校验模型编号；成功且网格一致后才写入调用者TL缓冲区。
size_t RunLocalFastAcoustic(const char *filename, double *tlOut, int &depthCount, int &rangeCount, const std::string &backend, int modelCode)
{
    if (!filename || !tlOut) throw std::invalid_argument(backend + ": input filename and output buffer are required");
    std::ifstream file(filename); if (!file) throw std::runtime_error(backend + ": cannot open " + filename);
    nlohmann::json config; file >> config;
    auto &local = config["LocalTL"]; if (local.is_null()) local = nlohmann::json::object();
    if ((config.contains("ModelCode") && config.at("ModelCode") != modelCode) || local.value("Backend", backend) != backend)
        throw std::invalid_argument(backend + ": JSON model selection conflicts with the requested FastAcoustic entry");
    local["Backend"] = backend;
    if (backend == "KRAKENC") {
        const auto mode = config.value("RunType", std::string("Coherent"));
        if (mode != "Coherent" && mode != "Incoherent") throw std::invalid_argument("KRAKENC requires Coherent or Incoherent RunType");
        if (!local.value("Krakenc", nlohmann::json::object()).contains("Coherence")) local["Krakenc"]["Coherence"] = mode;
    }
    const auto result = CalculateLocalTL(config);
    // 生成JSON中的接收网格就是调用者预分配的布局，适配器不得扩展它。
    const auto &rz = config.at("RecvDepth"), &rr = config.at("RecvRange");
    const std::size_t nz = rz.is_object() ? rz.at("NRz").get<std::size_t>() : rz.size();
    const std::size_t nr = rr.is_object() ? rr.at("NRr").get<std::size_t>() : rr.size();
    if (result.depthsM.size() != nz || result.rangesM.size() != nr || result.tlDb.size() != nz * nr) throw std::runtime_error(backend + ": result grid differs from input JSON");
    std::copy(result.tlDb.begin(), result.tlDb.end(), tlOut); depthCount = static_cast<int>(nz); rangeCount = static_cast<int>(nr);
    for (const auto &warning : result.warnings) std::cerr << backend << ": " << warning << '\n';
    return 0;
}
}

size_t FastAcoustic_RAM(const char *inputJson, double *tlOut, int &depthCount, int &rangeCount, std::string, std::string, int)
{
    return RunLocalFastAcoustic(inputJson, tlOut, depthCount, rangeCount, "RAM", 19);
}

size_t FastAcoustic_KRAKENC(const char *inputJson, double *tlOut, int &depthCount, int &rangeCount, std::string, std::string, int)
{
    return RunLocalFastAcoustic(inputJson, tlOut, depthCount, rangeCount, "KRAKENC", 20);
}

// [相对10.06] Bellhop配置走文件，追踪得到的S/B/V事件走内存；这里不返回传播损失或混响级。
bool FastAcoustic_HfmReverb(const char *argv, std::vector<std::vector<ReverbRayEvent>> &events, std::string &errorInfo)
{
    try
    {
        if (!argv || !*argv)
        {
            errorInfo = "FastAcoustic_HfmReverb: Bellhop config filename is empty";
            std::cout << errorInfo << std::endl;
            return false;
        }
        bhc_interface interface;
        interface.from_json(argv);
        if (!interface.getParams_const().hfmReverbOutput)
        {
            errorInfo = "FastAcoustic_HfmReverb requires RunType=HfmReverb";
            std::cout << errorInfo << std::endl;
            return false;
        }
        int numThreads = interface.getNumThreads();
        ThreadPool threadPool(numThreads);
        interface.setThreadPool(threadPool);
        interface.run();
        events = interface.getOutput_const().allReverbEventsFromRay;
        errorInfo.clear();
        return true;
    }
    catch (const std::exception &error)
    {
        errorInfo = "FastAcoustic_HfmReverb: " + std::string(argv ? argv : "") + ": " + error.what();
        std::cout << errorInfo << std::endl;
        return false;
    }
}

// [相对10.06] 从CalTLFast.cpp迁出的Bellhop入口保留原声强滤波和TL换算；本函数不隐式分派19/20。
size_t FastAcoustic(const char *argv, double *TLout, int &L_DEP, int &L_DIS, std::string baseFilename, std::string cnt_str, int mode)
{
    if (!argv || !TLout) throw std::invalid_argument("FastAcoustic: input filename and output buffer are required");
    std::ifstream configFile(argv);
    if (!configFile) throw std::runtime_error(std::string("FastAcoustic: cannot open ") + argv);
    nlohmann::json config; configFile >> config;
    if ((config.contains("LocalTL") && config.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")
        || config.value("ModelCode", 14) == 19 || config.value("ModelCode", 14) == 20)
        throw std::invalid_argument("FastAcoustic is the Bellhop entry; select FastAcoustic_RAM or FastAcoustic_KRAKENC in the business caller");
    // 获取输入的文件名
    std::string filename = argv;
    // 初始化接口并运行
    bhc_interface interface;
    interface.from_json(filename);              // 读取 JSON 文件
    int numThreads = interface.getNumThreads(); // 获取线程数
    ThreadPool threadPool(numThreads);          // 实例化线程池
    interface.setThreadPool(threadPool);        // 设置线程池
    interface.run();                            // 运行
    // interface.export_result(baseFilename, cnt_str,mode);
    int isz = 0;
    // TLout = new float[interface.params->Pos->NRz_per_range * interface.params->Pos->NRr]();
    L_DEP = interface.params->Pos->NRz_per_range;
    L_DIS = interface.params->Pos->NRr;
    uint32_t start_i = 0;
    if (interface.params->Pos->NRr == 1) start_i = 0;
    const bool useVerticalArray = interface.params->txVerticalArray.enable && !interface.output->u_VerticalArray.empty();
    for (int irz = 0; irz < interface.params->Pos->NRz_per_range; ++irz)
    {
        for (int ir = start_i; ir < interface.params->Pos->NRr; ++ir)
        {
            const size_t arrayAddr = static_cast<size_t>(irz) * interface.params->Pos->NRr + ir;
            const std::complex<float> P = useVerticalArray ? interface.output->u_VerticalArray[arrayAddr]
                                         : interface.output->u_AllSources[((static_cast<size_t>(isz) * interface.params->Pos->NRz_per_range + irz) * interface.params->Pos->NRr + ir)];
            // 计算传播损失
            float pressureMag = std::abs(P) * std::abs(P);                            // 对复数取绝对值
            TLout[irz * interface.params->Pos->NRr + ir] = pressureMag; // 先把绝对声强值赋予传播损失矩阵
        }
    }
    imgaussfilt2D_double(TLout, TLout, interface.params->Pos->NRz_per_range, interface.params->Pos->NRr, 1.0, 0);
    for (int irz = 0; irz < interface.params->Pos->NRz_per_range; ++irz)
    {
        for (int ir = start_i; ir < interface.params->Pos->NRr; ++ir)
        {
            float TL = std::sqrt(TLout[irz * interface.params->Pos->NRr + ir]);
            if (std::isnan(TL) || std::isinf(TL))
            {
                TL = 1e-6; // 判断如果存在nan或者inf则改为1e-6
            }
            else if (TL < 1e-8)
            {
                TL = 1e-8; // 判断小于1e-8，则等于1e-8
            }
            else
            {
                TL = TL;
            }
            float tlt = -20.0 * log10(TL); //-20lg计算TL
            double tlt_double = tlt;
            TLout[irz * interface.params->Pos->NRr + ir] = tlt_double;
            // if (ir == 1)
            //     TLout[irz * interface.params->Pos->NRr] = tlt_double;
        }
    }
    // 导出结果，传入不带后缀的文件名 MaxTL
    // interface.export_result(baseFilename);
    return 0;
}

void imgaussfilt2D_double(
    const double *data_in,
    double *data_out,
    int rows,
    int cols,
    double sigma,
    int ksize)
{
    // ========= Step1：自动核大小 =========
    if (ksize <= 0)
    {
        ksize = std::max(3, int(std::ceil(6 * sigma)));
        if (ksize % 2 == 0)
            ksize++;
    }
    int half = ksize / 2;
    // ========= Step2：生成1D高斯核 =========
    double *kernel = new double[ksize];
    double sum = 0.0;

    for (int i = -half; i <= half; ++i)
    {
        double val = std::exp(-(i * i) / (2 * sigma * sigma));
        kernel[i + half] = val;
        sum += val;
    }
    // 归一化
    for (int i = 0; i < ksize; ++i)
        kernel[i] /= sum;
    // ========= Step3：申请临时数组 =========
    double *temp = new double[rows * cols];
    // ========= 边界函数（镜像） =========
    auto reflect = [](int x, int max)
    {
        if (x < 0)
            return -x - 1;
        if (x >= max)
            return 2 * max - x - 1;
        return x;
    };
    // ========= Step4：行方向卷积 =========
    for (int i = 0; i < rows; ++i)
    {
        for (int j = 0; j < cols; ++j)
        {
            double acc = 0.0;

            for (int k = -half; k <= half; ++k)
            {
                int jj = reflect(j + k, cols);
                acc += data_in[i * cols + jj] * kernel[k + half];
            }

            temp[i * cols + j] = acc;
        }
    }
    // ========= Step5：列方向卷积 =========
    for (int j = 0; j < cols; ++j)
    {
        for (int i = 0; i < rows; ++i)
        {
            double acc = 0.0;

            for (int k = -half; k <= half; ++k)
            {
                int ii = reflect(i + k, rows);
                acc += temp[ii * cols + j] * kernel[k + half];
            }
            data_out[i * cols + j] = acc;
        }
    }
    // ========= Step6：释放内存 =========
    delete[] kernel;
    delete[] temp;
}
