#ifndef FAST_ACOUSTIC_H
#define FAST_ACOUSTIC_H

#include <cstddef>
#include <cstdint>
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
