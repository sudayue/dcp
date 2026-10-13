#pragma once
#include <cstddef>
#include <string>
#include <vector>
struct ReverbRayEvent;
// [相对10.06] 原Bellhop指针签名保留；19/20在业务调用处选择同型接口，HFM另返回事件集合。
size_t FastAcoustic(const char *inputJson, double *tlOut, int &depthCount, int &rangeCount,
    std::string baseFilename, std::string countTag, int outputMode);
// 三个同型入口均读取环境JSON，输出[depth][range]；业务层显式选择模型。
size_t FastAcoustic_RAM(const char *inputJson, double *tlOut, int &depthCount, int &rangeCount,
    std::string baseFilename, std::string countTag, int outputMode);
size_t FastAcoustic_KRAKENC(const char *inputJson, double *tlOut, int &depthCount, int &rangeCount,
    std::string baseFilename, std::string countTag, int outputMode);
// 与FastAcoustic相同：读取Bellhop配置文件；HfmReverb返回射线事件，不读取TL数组。
bool FastAcoustic_HfmReverb(const char *inputJson, std::vector<std::vector<ReverbRayEvent>> &events, std::string &errorInfo);
void imgaussfilt2D_double(const double *input, double *output, int rows, int cols, double sigma, int kernelSize);
