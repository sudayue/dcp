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
struct TlResult
{
    std::string calculationId;
    CalculationMode mode = CalculationMode::kSingle;
    ImplementationInfo implementation;
    std::vector<TlSection> sections;
    std::vector<SectionExecution> executions;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_RESULT_H
