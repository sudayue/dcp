#ifndef DCP_EXAMPLES_FAST_ACOUSTIC_DCP_FAST_ACOUSTIC_H
#define DCP_EXAMPLES_FAST_ACOUSTIC_DCP_FAST_ACOUSTIC_H

#include <cstddef>

/**
 * @brief 同步远程求解 Bellhop TL；读取原物理 JSON 文件，不重试、不回退本地。
 * @param inputJson 原物理 JSON 文件路径。
 * @param tlOut 调用者独占且至少容纳同一 JSON 接收网格 NRz×NRr 个 double 的缓冲区。
 * @param depthCount 成功后设置深度数，失败保持原值；调用前不作为容量。
 * @param rangeCount 成功后设置距离数，失败保持原值；调用前不作为容量。
 * @param outputMode 当前只接受 0（完整 TL）。
 * @return 成功返回 0；配置、输入、HTTP 或结果校验 失败抛异常，保持输出不变。
 * @note 固定调用同机 http://127.0.0.1:8710，复用 AcousticHttpBridge；默认总网络期限 120 秒。
 *       按关联请求校验完整正文、有限 TL 及请求网格后回填，不构建中间数值数组；结果上限为 256 MiB。
 */
size_t DcpFastAcoustic(const char* inputJson, double* tlOut, int& depthCount, int& rangeCount, int outputMode);

#endif  // DCP_EXAMPLES_FAST_ACOUSTIC_DCP_FAST_ACOUSTIC_H
