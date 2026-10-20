/**
 * @file TaskTypes.h
 * @brief 控制端根任务接纳元数据及任务协调运维快照值。
 */

#ifndef DCP_PLATFORM_TASK_TASK_TYPES_H
#define DCP_PLATFORM_TASK_TASK_TYPES_H

#include <chrono>
#include <cstddef>
#include <string>

#include "node/NodeTypes.h"

namespace dcp {

/** @brief 根任务接纳元数据；冻结准备时的选择，不拥有或借用业务正文。 */
struct RootTaskAdmission
{
    std::string requestId;
    RootSelection selected;
    std::chrono::steady_clock::time_point deadline;
    std::size_t inputSize = 0;  ///< 已拥有的完整输入长度，单位字节。
};

/** @brief 控制端同一同步边界采样的任务记录与真实信用。 */
struct TaskCoordinatorSnapshot
{
    std::size_t rootTrees = 0;
    std::size_t taskRecords = 0;
    std::size_t activeCalls = 0;
    std::size_t computeInvocations = 0;
    std::size_t awaitingExecutionExit = 0;
    std::size_t unknownExecutions = 0;
    std::size_t returnedExecutions = 0;
    std::size_t cancellingExecutions = 0;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_TASK_TASK_TYPES_H
