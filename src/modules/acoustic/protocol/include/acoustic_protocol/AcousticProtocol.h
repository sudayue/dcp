#ifndef DCP_ACOUSTIC_PROTOCOL_ACOUSTIC_PROTOCOL_H
#define DCP_ACOUSTIC_PROTOCOL_ACOUSTIC_PROTOCOL_H

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>

#include "acoustic/AcousticResultTypes.h"
#include "acoustic/AcousticTypes.h"

namespace dcp::acoustic {
inline constexpr unsigned int kSectionProtocolVersion = 2;
inline constexpr std::size_t kMaxCalculationRequestBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionMessageBytes = 64 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionResultBytes = 32 * 1024 * 1024;
inline constexpr std::size_t kMaxCalculationResultBytes = 256 * 1024 * 1024;
inline constexpr std::size_t kMaxCalculationSectionMetadataBytes = 32768;
inline constexpr std::size_t kMaxSectionGridCells = kMaxAcousticCells;
// 默认工作额度按接收正文与一份自有数组同时存活计费；codec 不建立第二份完整 protobuf 数组。
// 两份数组的系数不是任意元数据或接收余量的覆盖承诺，调用者须按实际 permit 提供工作额度。
inline constexpr std::size_t kMaxSectionDecodePeakBytes = 2 * kMaxSectionMessageBytes;
inline constexpr std::size_t kMaxSectionResultDecodePeakBytes = 2 * kMaxSectionResultBytes;
inline constexpr std::size_t kMaxCalculationDecodePeakBytes = 2 * kMaxCalculationResultBytes;

/** @brief 帧上限与工作内存额度独立；0 限值选择对应操作默认。
 * memoryLimit 包含接收缓冲和返回值实际 capacity；可由会话 permit 或 SDK 的实际预算明确提供。
 * receivedCapacity=0 只证明借用视图的可见长度；持有 string 的调用者传 capacity()+1。
 */
struct DecodeOptions
{
    std::size_t frameLimit = 0;
    std::size_t memoryLimit = 0;
    std::size_t receivedCapacity = 0;
};

/** @brief 已准备的断面业务调用；关联键由插件管理，数值输入不含任务身份。 */
struct SectionTask
{
    SectionKey key;
    SectionInput input;
    PreparationRecord preparation;
};

/** @brief 只携带成功业务值；执行失败由公共执行结果表达，不编码为填充场。 */
struct SectionResult
{
    SectionKey key;
    Source source;
    SolverSettings effectiveSolver;
    FieldResult field;
    PreparationRecord preparation;
};

/** @brief 格式/关联失败与资源额度失败分开表达，调用者不依赖诊断文案判断。 */
enum class CodecFailureCode
{
    kInvalidPayload,
    kCapacity
};

struct SectionCodecFailure
{
    std::string message;
    CodecFailureCode code = CodecFailureCode::kInvalidPayload;
};
struct CalculationCodecFailure
{
    std::string message;
    CodecFailureCode code = CodecFailureCode::kInvalidPayload;
};

/** @brief 拥有型业务值与唯一 acoustic_v2.proto 正文互转，不暴露生成类型或数值实现。 */
class SectionCodec final
{
public:
    /** @brief 借用已准备输入；实际阵元须已展开，不生成阵元、不重新量化或规范化。 */
    static std::variant<std::string, SectionCodecFailure> EncodeTask(
        const SectionTask& value, std::size_t maximumSize = kMaxSectionMessageBytes
    );
    /** @brief 分配前检查 schema、presence、形状及累计额度；峰值包含接收容量和返回值实际 capacity。
     * @param options 显式帧、会话工作额度及实际接收容量；不在解码时重采样或准备物理值。
     */
    static std::variant<SectionTask, SectionCodecFailure> DecodeTask(
        std::string_view bytes, const DecodeOptions& options = {}
    );
    /** @brief 一次分配发布正文，保留实际 double、统计 presence 和业务键。 */
    static std::variant<std::string, SectionCodecFailure> EncodeResult(
        const SectionResult& value, std::size_t maximumSize = kMaxSectionResultBytes
    );
    /** @brief 完整接收后返回自有数组；拒绝 v1、错 body、重复字段及不一致统计。 */
    static std::variant<SectionResult, SectionCodecFailure> DecodeResult(
        std::string_view bytes, const DecodeOptions& options = {}
    );
};

/** @brief 完整工况结果计长后一次分配，不复制完整 loss 至 protobuf；预算可降低但不可扩大。 */
std::variant<std::string, CalculationCodecFailure> EncodeCalculationResult(
    const CalculationResult& value, std::size_t maximumSize = kMaxCalculationResultBytes
);
/** @brief 解码有序工况、方向、裁前摘要及真实回执；峰值包含接收正文和所有返回值 capacity。 */
std::variant<CalculationResult, CalculationCodecFailure> DecodeCalculationResult(
    std::string_view bytes, const DecodeOptions& requested = {}
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PROTOCOL_ACOUSTIC_PROTOCOL_H
