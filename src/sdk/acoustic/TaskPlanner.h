#ifndef DCP_ACOUSTIC_TASK_PLANNER_H
#define DCP_ACOUSTIC_TASK_PLANNER_H

#include <optional>
#include <variant>
#include <vector>

#include "acoustic/SectionTask.h"
#include "dcp/acoustic/CalculationError.h"
#include "dcp/acoustic/TlRequest.h"

namespace dcp::acoustic {
struct PlannedTask
{
    std::size_t sectionIndex;
    SourceRole sourceRole;
    double sourceDepthM;
};
/** @brief 校验公开物理输入和首期已支持组合；不读取文件或访问网络。 */
std::optional<CalculationError> ValidateRequest(const TlRequest& request);
/** @brief 轻量规划 N/2N 个任务；以所选声速最大深度作保守输出预留，不提前读取全部环境。 */
std::variant<std::vector<PlannedTask>, CalculationError> PlanTasks(const TlRequest& request, double maximumDepthM,
                                                                   std::size_t maxResultBytes);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TASK_PLANNER_H
