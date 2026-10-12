/** @brief Job 最终结果使用本地 FileStore；TTL 与 Job 状态由 JobRegistry 维护。 */
#ifndef DCP_PLATFORM_JOB_JOB_RESULT_STORE_H
#define DCP_PLATFORM_JOB_JOB_RESULT_STORE_H

#include "payload/FileStore.h"

namespace dcp {
using JobResultStoreOptions = payload::FileStoreOptions;
using ResultStoreCode = payload::FileCode;
using ResultStoreFailure = payload::FileFailure;
using JobResultStoreSnapshot = payload::FileStoreSnapshot;
using JobResultLease = payload::FileLease;
using ResultStoreReadResult = payload::FileReadResult;
using JobResultStore = payload::FileStore;
}  // namespace dcp
#endif
