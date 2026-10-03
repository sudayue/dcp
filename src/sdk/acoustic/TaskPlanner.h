#ifndef DCP_ACOUSTIC_TASK_PLANNER_H
#define DCP_ACOUSTIC_TASK_PLANNER_H

#include <optional>
#include <variant>
#include <vector>

#include "Protocol/Acoustic/SectionMessages.h"
#include "dcp/acoustic/CalculationError.h"
#include "dcp/acoustic/TlRequest.h"

namespace dcp::acoustic {
struct PlannedSource
{
    SourceRole sourceRole;
    double sourceDepthM;
};
/** @brief 一次请求的角色规则；由 PlanTasks 生成并由 CalculationSession 独占持有。
 * @note sources 对所有方位相同，按单源或发射、接收的顺序排列；不持有环境数组。
 */
struct TaskPlan
{
    std::vector<PlannedSource> sources;
    std::size_t sectionCount = 0;
    bool applyObservation = false;

    /** @brief 合法计划最多 64 个方位、每方位 2 个角色，乘积不会溢出。 */
    std::size_t TaskCount() const { return sectionCount * sources.size(); }
};
/** @brief 校验公开请求并一次确定角色、深度和观测策略；不读取文件或访问网络。 */
std::variant<TaskPlan, CalculationError> PlanTasks(const TlRequest& request);
/** @brief 用所选声速最大深度检查总结果预留；不提前读取各方位环境。
 * @param plan 由同一 request 成功生成的计划。
 * @return 预留超过预算或网格规模无效时返回容量失败。
 */
std::optional<CalculationError> CheckResultBudget(
    const TlRequest& request, const TaskPlan& plan, double maximumDepthM, std::size_t maxResultBytes
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TASK_PLANNER_H
