#ifndef FAST_ACOUSTIC_H
#define FAST_ACOUSTIC_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

class ThreadPool;

enum class FastAcousticStatus
{
    kSucceeded,
    kInvalidArgument,
    kUnavailable,
    kExecutionFailed
};

/** 拥有完整 TL 场；深度主序，TLout 单位为 dB。 */
struct FastAcousticLocalResult
{
    std::uint32_t NRz = 0;
    std::uint32_t NRr = 0;
    std::uint32_t NumThreads = 0;
    std::vector<double> TLout;
};

/** @brief 一次binary输出的字节额度及同步检查点；检查点只在本次调用中借用。 */
struct FastAcousticOutputOptions
{
    std::size_t maxResultBytes = 256 * 1024 * 1024;
    std::function<void()> checkpoint;
};

/** @brief 本次实际线程数和阶段耗时；失败时同样更新，encodingStarted表明已进入编码阶段。 */
struct FastAcousticRunStatistics
{
    std::uint32_t actualThreads = 0;
    double solveMs = 0;
    double encodeMs = 0;
    bool encodingStarted = false;
};

/** @brief 一次求解并交付请求所选的完整acoustic_raw_v1二进制，保留全部11类结果。
 * @param input 已解析的原物理JSON；NumThreads由原核读取，调用者负责配置与借用池匹配的线程额度。
 * @param pool 借用至本次求解和编码全部退出，不负责关闭该池。
 * @param options 正文字节上限和可选检查点；从求解前开始，在求解后、编码批次及返回前同步调用。
 * @param stats 每次调用重新记录；异常时保留已经完成和当前失败阶段的耗时。
 * @return 完整二进制正文；失败或检查点抛异常时不交付部分正文。
 * @note 检查点不进入原核工作线程，不中断已开始的求解；任何异常保持原类型向调用方传播。
 */
std::string FastAcousticBinary(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticOutputOptions& options,
    FastAcousticRunStatistics& stats
);

struct ReverbRayEvent;
/** 原 HFM 文件入口；失败清空事件并返回 false，message 给出原因，不写出 CSV。 */
bool FastAcoustic_HfmReverb(
    const char* inputJson, std::vector<std::vector<ReverbRayEvent>>& events, std::string& message
);

/** 求解单频矩形 Bellhop TL 内存配置，借用常驻池；返回前排空本次任务。
 * @param result 仅成功时更新为完整声场，失败保持原值。
 * @param message 失败说明；成功清空。库和原核标准异常在此转换为状态码。
 * @return 成功、参数无效、资源不足或执行失败；主动失败不使用异常中转。
 * @note 求解开始后执行至完成，不接收取消或期限；调用方必须保留全部借用资源直至返回。
 * @note 构造错误信息本身仍可能分配失败；非标准异常继续传播。
 */
FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool, FastAcousticLocalResult& result, std::string& message
);

/** 读取原 Bellhop JSON 文件并交付完整 TL 场；保留原文件入口签名。
 * @note 沿用原解析和运行模式，可处理原有多频 TL；不采用内存入口的单频矩形限制。
 * @note 输出沿用原入口的首声源或垂直阵场选择；无 TL 声场时抛出异常。
 * @param tlOut 调用者按输入接收网格分配的可写缓冲区，函数无法独立验证其容量。
 * @param baseFilename 原签名占位，不写出文件。
 * @param countTag 原签名占位，不参与计算。
 * @param outputMode 原签名占位，不参与计算。
 * @return 成功返回 0；失败抛出标准异常，输出缓冲和维度保持原值。
 */
std::size_t FastAcoustic(
    const char* inputJson, double* tlOut, int& depthCount, int& rangeCount, std::string baseFilename,
    std::string countTag, int outputMode
);

void imgaussfilt2D_double(const double* input, double* output, int rows, int cols, double sigma, int kernelSize);

#endif
