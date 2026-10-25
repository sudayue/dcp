#ifndef FAST_ACOUSTIC_H
#define FAST_ACOUSTIC_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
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

/** BAC1 结果块类型；数值固定，不使用原核枚举的内存布局。 */
enum class FastAcousticBlockType : std::uint32_t
{
    kMetadata = 1,
    kTl = 2,
    kField = 3,
    kRays = 4,
    kArrivals = 5,
    kEvents = 6,
    kBroadband = 7,
    kArray = 8,
    kCollisions = 9
};

using FastAcousticValues = std::variant<
    std::vector<std::int32_t>, std::vector<std::uint64_t>, std::vector<float>, std::vector<double>,
    std::vector<std::uint8_t>>;

/** 拥有连续标量的科学数据列；dimensions 的乘积等于 values 的有效元素数。 */
struct FastAcousticColumn
{
    std::string name;
    std::vector<std::uint64_t> dimensions;
    FastAcousticValues values;
};

/** 同一结果种类的有效数据；metadata 记录角色、单位及不可用信息，不存原核指针。 */
struct FastAcousticResultBlock
{
    FastAcousticBlockType type;
    nlohmann::json metadata = nlohmann::json::object();
    std::vector<FastAcousticColumn> columns = {};
};

/** 本次求解的完整有效结果；各块独立拥有数据，允许已计算但为空的结果。 */
struct FastAcousticResult
{
    std::uint32_t numThreads = 0;
    std::vector<FastAcousticResultBlock> blocks;
};

/** 执行原核已支持的 Bellhop 模式并提取有效结果；失败保持 result。
 * 不预校验物理参数、不取消运行、不调用文件导出；缺省模式为 Coherent。
 * 尚无有效实现的数据只在元数据标记，不返回未初始化或无效缓冲。
 */
FastAcousticStatus FastAcousticRun(
    const nlohmann::json& input, ThreadPool& pool, FastAcousticResult& result, std::string& message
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
