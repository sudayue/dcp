#ifndef FAST_ACOUSTIC_H
#define FAST_ACOUSTIC_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

class ThreadPool;

/** 默认工作额度覆盖已解析 DOM、模型/Eigen、数值输出与转换临时值；线程池固定开销另计。 */
inline constexpr std::size_t kFastAcousticDefaultMaxWorkBytes = 256U * 1024U * 1024U;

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

/** 校验并求解内存配置，借用常驻池；返回前排空本次任务。
 * @param maxWorkBytes 已解析输入、求解和结果转换共同遵循的容量上限。
 * @param result 仅成功时更新为完整声场，失败保持原值。
 * @param message 失败说明；成功清空。库和原核标准异常在此转换为状态码。
 * @return 成功、参数无效、资源不足或执行失败；主动失败不使用异常中转。
 * @note 求解开始后执行至完成，不接收取消或期限；调用方必须保留全部借用资源直至返回。
 * @note 构造错误信息本身仍可能分配失败；非标准异常继续传播。
 */
FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool, std::size_t maxWorkBytes, FastAcousticLocalResult& result,
    std::string& message
);

void imgaussfilt2D_double(const double* input, double* output, int rows, int cols, double sigma, int kernelSize);

#endif
