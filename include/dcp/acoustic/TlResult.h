#ifndef DCP_ACOUSTIC_TL_RESULT_H
#define DCP_ACOUSTIC_TL_RESULT_H

#include <string>
#include <vector>

#include "CalculationParameters.h"
#include "TlSection.h"

namespace dcp::acoustic {
struct ImplementationInfo
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};
/** @brief 仅全部必需任务成功且汇总校验通过时返回；数组生命周期不依赖客户端。 */
struct TlResult
{
    std::string calculationId;
    CalculationMode mode = CalculationMode::kSingle;
    ImplementationInfo implementation;
    std::vector<TlSection> sections;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_RESULT_H
