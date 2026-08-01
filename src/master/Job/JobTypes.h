/**
 * @file JobTypes.h
 * @brief Master 进程内 Job 管理类型
 */

#ifndef DCP_MASTER_JOB_JOB_TYPES_H
#define DCP_MASTER_JOB_JOB_TYPES_H

#include <cstdint>
#include <string>

#include "Worker/WorkerTypes.h"

namespace dcp::master {

enum class JobState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    WorkerSession worker;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::uint64_t acceptedRevision = 0;
};

struct WorkerJobEvent
{
    WorkerSession worker;
    std::string jobId;
    std::uint64_t revision = 0;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

}  // namespace dcp::master

#endif  // DCP_MASTER_JOB_JOB_TYPES_H
