/**
 * @file JobModel.cpp
 * @brief 作业和任务模型实现
 */

#include "JobModel.h"

namespace dcp {

/**
 * @brief 任务状态转字符串
 * @param status 任务状态枚举值
 * @return 对应的状态字符串
 */
std::string TaskStatusToString(TaskStatus status) {
    switch (status) {
        case TaskStatus::kPending:
            return "PENDING";
        case TaskStatus::kRunning:
            return "RUNNING";
        case TaskStatus::kSuccess:
            return "SUCCESS";
        case TaskStatus::kFailed:
            return "FAILED";
        case TaskStatus::kCanceling:
            return "CANCELING";
        case TaskStatus::kCanceled:
            return "CANCELED";
        default:
            return "UNKNOWN";
    }
}

/**
 * @brief 作业状态转字符串
 * @param status 作业状态枚举值
 * @return 对应的状态字符串
 */
std::string JobStatusToString(JobStatus status) {
    switch (status) {
        case JobStatus::kPending:
            return "PENDING";
        case JobStatus::kRunning:
            return "RUNNING";
        case JobStatus::kSuccess:
            return "SUCCESS";
        case JobStatus::kFailed:
            return "FAILED";
        case JobStatus::kCanceling:
            return "CANCELING";
        case JobStatus::kCanceled:
            return "CANCELED";
        default:
            return "UNKNOWN";
    }
}

}  // namespace dcp
