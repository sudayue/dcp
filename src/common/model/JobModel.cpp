/**
 * @file JobModel.cpp
 * @brief 作业模型实现
 */

#include "JobModel.h"

namespace dcp {

/**
 * @brief 作业状态转字符串
 * @param status 作业状态枚举值
 * @return 对应的状态字符串
 */
std::string JobStatusToString(JobStatus status) {
    switch (status) {
        case JobStatus::kRunning:
            return "RUNNING";
        case JobStatus::kSuccess:
            return "SUCCESS";
        case JobStatus::kFailed:
            return "FAILED";
        default:
            return "UNKNOWN";
    }
}

}  // namespace dcp
