#ifndef DCP_FAST_ACOUSTIC_RESULT_SERIALIZATION_H
#define DCP_FAST_ACOUSTIC_RESULT_SERIALIZATION_H

#include <string>

#include "AcousticExecutor.h"
#include "AcousticResultFormat.h"

class bhc_interface;
struct FastAcousticLocalResult;

namespace dcp::fast_acoustic_plugin {
/** @brief 从同一有效原核快照直接编码所选表示；native和可选TL仅借用至返回，失败不交付部分正文。 */
std::string EncodeAcousticResult(
    const bhc_interface& execution, const fast_acoustic_result::RequestContext& context,
    const FastAcousticLocalResult* tl, const AcousticExecutionOptions& options
);
}  // namespace dcp::fast_acoustic_plugin
#endif
