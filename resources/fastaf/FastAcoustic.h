#ifndef FAST_ACOUSTIC_H
#define FAST_ACOUSTIC_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

class ThreadPool;

/** 本次求解控制；回调可由多个工作线程并发调用，借用至本次求解实际退出。 */
struct FastAcousticControl
{
    std::function<bool()> cancelRequested;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    // 包含已解析 DOM、模型/Eigen、数值输出与转换临时值；线程池固定开销另计。
    std::size_t maxWorkBytes = 256U * 1024U * 1024U;
};

enum class FastAcousticStatus
{
    kSucceeded,
    kInvalidArgument,
    kUnavailable,
    kCancelled,
    kTimeout,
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
 * @param result 仅成功时更新为完整声场，失败保持原值。
 * @param message 失败说明；成功清空。库和原核标准异常在此转换为状态码。
 * @return 成功、参数无效、资源不足、取消、超时或执行失败；主动失败不使用异常中转。
 * @note 构造错误信息本身仍可能分配失败；非标准异常继续传播。
 */
FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticControl& control, FastAcousticLocalResult& result,
    std::string& message
);
/** 查询取消/期限；停止时写入原因，不以异常表示停止。 */
FastAcousticStatus CheckFastAcousticControl(const FastAcousticControl* control, std::string& message);

void imgaussfilt2D_double(const double* input, double* output, int rows, int cols, double sigma, int kernelSize);

#endif
