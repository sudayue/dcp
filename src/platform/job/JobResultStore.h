/** @brief Job 最终结果使用本地 FileStore；绝对 UTC 留存期限由结果索引维护，任务表不跨重启恢复。 */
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
