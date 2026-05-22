/**
 * @file service/ResultPersister.cpp
 * @brief 作业结果持久化器实现
 */

#include "ResultPersister.h"

#include <filesystem>
#include <fstream>

#include "utils/log.h"

namespace dcp {

bool ResultPersister::IsSafeFilenameComponent(const std::string& name) {
    if (name.empty() || name.find('/') != std::string::npos ||
        name.find('\\') != std::string::npos || name.find('\0') != std::string::npos ||
        name == "." || name == ".." || name.find("../") != std::string::npos) {
        return false;
    }
    return true;
}

void ResultPersister::Persist(const std::string& jobId,
                              const std::string& outputDir,
                              const dcp::plugin::v1::AlgorithmResult& algoResult,
                              JobRuntime* jobRuntime) {
    switch (algoResult.result_type()) {
        case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF:
            PersistFileRef(jobId, outputDir, algoResult, jobRuntime);
            break;
        case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_JSON:
        case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT:
            PersistInline(jobId, algoResult, jobRuntime);
            break;
        default: {
            dcp::plugin::v1::AlgorithmResult emptyResult;
            jobRuntime->SetJobResult(jobId, JobState::kData, emptyResult, "ok");
            break;
        }
    }
}

void ResultPersister::PersistFileRef(const std::string& jobId,
                                     const std::string& outputDir,
                                     const dcp::plugin::v1::AlgorithmResult& algoResult,
                                     JobRuntime* jobRuntime) {
    const std::string& resultFilename = algoResult.result_filename();
    const std::string& resultData = algoResult.result_data();

    if (!IsSafeFilenameComponent(resultFilename)) {
        ERRLOG("Rejected unsafe result filename: %s", resultFilename.c_str());
        dcp::plugin::v1::AlgorithmResult empty;
        jobRuntime->SetJobResult(jobId, JobState::kFailed, empty, "unsafe result filename rejected");
        return;
    }

    std::string dir = outputDir + "/" + jobId;
    std::filesystem::create_directories(dir);
    std::string resultRef = dir + "/" + resultFilename;

    std::ofstream ofs(resultRef, std::ios::binary);
    if (!ofs.is_open()) {
        ERRLOG("Failed to open result file: %s", resultRef.c_str());
        dcp::plugin::v1::AlgorithmResult empty;
        jobRuntime->SetJobResult(jobId, JobState::kFailed, empty, "failed to open result file");
        return;
    }
    ofs.write(resultData.data(), static_cast<std::streamsize>(resultData.size()));
    if (!ofs.good()) {
        ERRLOG("Failed to write result file: %s", resultRef.c_str());
        dcp::plugin::v1::AlgorithmResult empty;
        jobRuntime->SetJobResult(jobId, JobState::kFailed, empty, "failed to write result file");
        return;
    }

    std::string canonicalPath = std::filesystem::weakly_canonical(resultRef).string();

    dcp::plugin::v1::AlgorithmResult storageResult;
    storageResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    storageResult.set_result_filename(resultFilename);
    jobRuntime->SetJobResult(jobId, JobState::kRef, storageResult, "ok");
}

void ResultPersister::PersistInline(const std::string& jobId,
                                    const dcp::plugin::v1::AlgorithmResult& algoResult,
                                    JobRuntime* jobRuntime) {
    jobRuntime->SetJobResult(jobId, JobState::kData, algoResult, "ok");
}

}  // namespace dcp
