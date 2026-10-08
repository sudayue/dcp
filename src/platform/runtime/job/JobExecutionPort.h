/** @brief Job 运行时与根任务协调器之间的行为合同。 */
#ifndef DCP_PLATFORM_RUNTIME_JOB_JOB_EXECUTION_PORT_H
#define DCP_PLATFORM_RUNTIME_JOB_JOB_EXECUTION_PORT_H

#include <functional>
#include <optional>
#include <string>

#include "core/job/JobTypes.h"
#include "core/node/WorkerTypes.h"
#include "core/task/TaskTypes.h"

namespace dcp {
/** @brief 执行只发起一次；完成允许内联，所有端口目标保活至 Job 与任务树排空。 */
struct JobExecutionPort
{
    std::function<void(
        WorkerDispatchTarget, execution_contract::ExecutionInvocation, JobTimePoint, execution_contract::ExecutionDone
    )>
        execute;
    std::function<std::optional<execution_contract::ExecutionOutcome>(
        const std::string&, execution_contract::ExecutionInvocation&, JobTimePoint
    )>
        admitRoot{};
    std::function<void(const std::string&)> finishRoot{};
    std::function<void(const std::string&, execution_contract::ExecutionCode)> cancelRoot{};
    std::function<TaskCoordinatorSnapshot()> taskSnapshot{};
    std::function<data::DataStatistics()> dataSnapshot{};
    std::function<std::optional<execution_contract::ExecutionProgress>(const std::string&)> rootProgress{};
};
}  // namespace dcp

#endif
