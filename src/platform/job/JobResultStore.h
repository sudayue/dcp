/** @brief Job 最终结果使用本地 FileStore；TTL 与 Job 状态由 JobRegistry 维护。 */
#ifndef DCP_PLATFORM_JOB_JOB_RESULT_STORE_H
#define DCP_PLATFORM_JOB_JOB_RESULT_STORE_H

#include "infra/storage/FileStore.h"

namespace dcp {
using JobResultStoreOptions = storage::FileStoreOptions;
using ResultStoreCode = storage::FileCode;
using ResultStoreFailure = storage::FileFailure;
using JobResultStoreSnapshot = storage::FileStoreSnapshot;
using JobResultLease = storage::FileLease;
using ResultStoreReadResult = storage::FileReadResult;
using JobResultStore = storage::FileStore;
}  // namespace dcp
#endif
