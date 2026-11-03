#ifndef DCP_FAST_ACOUSTIC_RESULT_SERIALIZATION_H
#define DCP_FAST_ACOUSTIC_RESULT_SERIALIZATION_H

#include <string>

#include "AcousticExecutor.h"
#include "AcousticResultFormat.h"

class bhc_interface;
struct FastAcousticLocalResult;

namespace dcp::fast_acoustic_plugin {
/** @brief 从同一有效原核快照直接编码 binary；native和可选TL仅借用至返回，失败不交付部分正文。
 * @pre execution 已成功完成 run，context 来自同一请求；选择 TL 时，tl 为该快照的 CalculateFastAcousticTl 结果。
 * 复用原核的数组有效范围和 TL 数值保证；编码只约束线上表示、计长、容量与停止，不回解码自产正文。
 */
std::string EncodeAcousticResult(
    const bhc_interface& execution, const fast_acoustic_result::RequestContext& context,
    const FastAcousticLocalResult* tl, const AcousticExecutionOptions& options
);
}  // namespace dcp::fast_acoustic_plugin
#endif
