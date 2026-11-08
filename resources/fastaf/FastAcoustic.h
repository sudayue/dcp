#ifndef FAST_ACOUSTIC_H
#define FAST_ACOUSTIC_H

#include <cstddef>
#include <string>
#include <vector>

struct ReverbRayEvent;
/** 原 HFM 文件入口；失败清空事件并返回 false，message 给出原因，不写出 CSV。 */
bool FastAcoustic_HfmReverb(
    const char* inputJson, std::vector<std::vector<ReverbRayEvent>>& events, std::string& message
);

/** 读取原 Bellhop JSON 文件并交付完整 TL 场；保留原文件入口签名。
 * @note 沿用原解析和运行模式，可处理原有多频 TL；与统一结果入口共用 TL 后处理。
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
