/**
 * @file JobModel.h
 * @brief 作业/错误码等通用数据模型
 *
 * 定义 JobState、ErrorCode 等枚举。
 * 用于 Master 与 Worker 之间的数据交换。
 *
 * 状态流转：RUNNING->SUCCESS/FAILED。
 */

#ifndef DCP_COMMON_MODEL_JOB_MODEL_H
#define DCP_COMMON_MODEL_JOB_MODEL_H

#include <cstdint>
#include <string>

namespace dcp {

/** 作业状态。由 Master 直接管理。 */
enum class JobState {
    kRunning = 0,   ///< 运行中
    kSuccess = 1,   ///< 成功
    kFailed = 2,    ///< 失败
};

/** 统一业务错误码。0=成功；1xxx=请求侧；2xxx=服务侧。 */
enum class ErrorCode {
    kOk = 0,
    kInvalidArgument = 1001,  ///< 参数无效
    kNotFound = 1002,         ///< 资源不存在
    kConflict = 1003,         ///< 状态冲突
    kInternal = 2001,         ///< 内部错误
    kUnavailable = 2002,     ///< 服务不可用
    kTimeout = 2003,         ///< 超时
};

inline const char* JobStateToString(JobState state) {
    switch (state) {
        case JobState::kRunning: return "RUNNING";
        case JobState::kSuccess: return "SUCCESS";
        case JobState::kFailed: return "FAILED";
        default: return "UNKNOWN";
    }
}

inline bool IsJobSuccess(JobState state) {
    return state == JobState::kSuccess;
}

inline bool IsJobTerminal(JobState state) {
    return state == JobState::kFailed || state == JobState::kSuccess;
}

}  // namespace dcp

#endif  // DCP_COMMON_MODEL_JOB_MODEL_H
