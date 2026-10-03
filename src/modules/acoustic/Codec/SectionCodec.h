#ifndef DCP_ACOUSTIC_SECTION_CODEC_H
#define DCP_ACOUSTIC_SECTION_CODEC_H

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>

#include "acoustic/SectionResult.h"

namespace dcp::acoustic {
inline constexpr std::string_view kTlOperation = "acoustic.tl.section";
inline constexpr std::string_view kSectionTaskSchema = "acoustic.section.task";
inline constexpr std::string_view kSectionResultSchema = "acoustic.section.result";
inline constexpr unsigned int kSectionProtocolVersion = 1;
inline constexpr std::size_t kMaxSectionMessageBytes = 64 * 1024 * 1024;
inline constexpr std::size_t kMaxSectionGridCells = 2 * 1024 * 1024;

/** @brief 业务字节失败原因；不携带部分有效任务或结果。 */
struct SectionCodecFailure
{
    std::string message;
};

/** @brief 拥有的业务对象与独立 v1 protobuf 字节之间转换；不暴露生成类型。 */
class SectionCodec final
{
public:
    /** @brief 编码拥有的断面；限制编码体积与数组维度，不执行数值求解。 */
    static std::variant<std::string, SectionCodecFailure> EncodeTask(const SectionTask& task);
    /** @brief 拒绝错误版本、截断、超体积和关联字段；物理输入由求解入口校验。 */
    static std::variant<SectionTask, SectionCodecFailure> DecodeTask(std::string_view bytes);
    /** @brief 编码有限的实际轴与 TL；维度、关联和统计值必须一致。 */
    static std::variant<std::string, SectionCodecFailure> EncodeResult(const SectionResult& result);
    /** @brief 返回自有数组，原 double 值无重采样；坏结果返回明确失败。 */
    static std::variant<SectionResult, SectionCodecFailure> DecodeResult(std::string_view bytes);
};
}  // namespace dcp::acoustic
#endif  // DCP_ACOUSTIC_SECTION_CODEC_H
