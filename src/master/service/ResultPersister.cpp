/**
 * @file service/ResultPersister.cpp
 * @brief 作业结果持久化器实现
 */

#include "ResultPersister.h"

namespace dcp {

void ResultPersister::Persist(const std::string& jobId,
                              const dcp::plugin::v1::AlgorithmResult& algoResult,
                              JobRuntime* jobRuntime) {
    jobRuntime->SetJobResult(jobId, JobState::kData, algoResult, "ok");
}

}  // namespace dcp
