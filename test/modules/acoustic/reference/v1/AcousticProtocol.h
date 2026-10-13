#ifndef DCP_ACOUSTIC_PROTOCOL_ACOUSTIC_PROTOCOL_H_REFERENCE_V1
#define DCP_ACOUSTIC_PROTOCOL_ACOUSTIC_PROTOCOL_H_REFERENCE_V1

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "AcousticTypes.h"

namespace dcp::acoustic::reference_v1 {
// 线上字节合同：宿主广告、执行器和codec引用同一值；实例可降低，不能扩大。
inline constexpr std::size_t kMaxCalculationRequestBytes = 16 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionMessageBytes = 64 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionResultBytes = 32 * 1024 * 1024;
inline constexpr std::size_t kMaxCalculationResultBytes = 256 * 1024 * 1024;
// 完整结果每断面元数据上限；Workflow对每份准备/结果另预留同等元数据空间，场数组独立计费。
inline constexpr std::size_t kMaxCalculationSectionMetadataBytes = 32768;

/** @brief 业务关联；物理声源参数仅由任务输入或结果消息各自持有。 */
struct SectionIdentity
{
    std::string calculationId;
    std::string taskId;
    std::size_t sectionIndex = 0;
    SourceRole sourceRole = SourceRole::kSingle;
    double bearing = 0.0;  ///< 单位：度。

    /** @brief 比较完整业务关联；方位按原始数值精确比较，不归一化或使用容差。 */
    bool operator==(const SectionIdentity& other) const
    {
        return calculationId == other.calculationId && taskId == other.taskId && sectionIndex == other.sectionIndex &&
               sourceRole == other.sourceRole && bearing == other.bearing;
    }
    bool operator!=(const SectionIdentity& other) const { return !(*this == other); }
};
struct SectionTaskMessage
{
    SectionIdentity identity;
    PreparationRecord preparation;
    SectionInput input;
};
struct SectionResultMessage
{
    SectionIdentity identity;
    SectionOutput output;
};

struct ImplementationInfo
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};
/** @brief 每个实际子执行的业务关联和平台验证回执；保留双角色和重复方位的独立身份。 */
struct SectionExecution
{
    std::size_t sectionIndex = 0;
    SourceRole sourceRole = SourceRole::kSingle;
    std::string taskId;
    ImplementationInfo implementation;
    std::string operation;
    std::string pluginInstanceId;
};
/** @brief 仅全部必需任务成功且汇总校验通过时返回；数组生命周期不依赖客户端。 */
struct CompletedResult
{
    std::string calculationId;
    CalculationMode mode = CalculationMode::kSingle;
    ImplementationInfo implementation;
    std::vector<TlSection> sections;
    std::vector<SectionExecution> executions;
};

inline constexpr unsigned int kSectionProtocolVersion = 1;
inline constexpr std::size_t kMaxSectionGridCells = kMaxAcousticCells;

/** @brief 业务字节失败原因；不携带部分有效任务或结果。 */
struct SectionCodecFailure
{
    std::string message;
};

/** @brief 拥有的业务对象与独立 v1 protobuf 字节之间转换；不暴露生成类型。 */
class SectionCodec final
{
public:
    /** @brief 同步借用输入编码断面；返回后不保留引用，限制编码体积与数组维度。 */
    static std::variant<std::string, SectionCodecFailure> EncodeTask(
        const SectionIdentity& identity, const PreparationRecord& preparation, const SectionInput& input
    );
    /** @brief 分配前检查帧及累计字段额度；拒绝错误版本、截断和关联字段，物理输入由求解入口校验。 */
    static std::variant<SectionTaskMessage, SectionCodecFailure> DecodeTask(std::string_view bytes);
    /** @brief 编码有限的实际轴与 TL；维度、关联和统计值必须一致。 */
    static std::variant<std::string, SectionCodecFailure> EncodeResult(const SectionResultMessage& message);
    /** @brief 分配前检查累计字段额度；返回自有数组，原 double 值无重采样，坏结果返回明确失败。 */
    static std::variant<SectionResultMessage, SectionCodecFailure> DecodeResult(std::string_view bytes);
};

struct CalculationCodecFailure
{
    std::string message;
};
/** @brief 完整protobuf v1；先核对实际轴、回执和字节数，再一次分配输出。
 * 不建立第二份完整TL protobuf数组；失败不交付部分编码，maximumBytes可降低发布上限。
 */
std::variant<std::string, CalculationCodecFailure> EncodeCalculationResult(
    const CompletedResult& result, std::size_t maximumBytes = kMaxCalculationResultBytes
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PROTOCOL_ACOUSTIC_PROTOCOL_H_REFERENCE_V1
