/** @brief Job最终结果使用通用有界BlobStore；TTL与Job状态由JobRegistry维护。 */
#ifndef DCP_PLATFORM_RUNTIME_JOB_JOB_RESULT_STORE_H
#define DCP_PLATFORM_RUNTIME_JOB_JOB_RESULT_STORE_H

#include "common/Data/runtime/BlobStore.h"

namespace dcp {
using JobResultStoreOptions = BlobStoreOptions;
using ResultStoreCode = BlobCode;
using ResultStoreFailure = BlobFailure;
using JobResultStoreSnapshot = BlobStoreSnapshot;
using JobResultLease = BlobLease;
using ResultStoreReadResult = BlobReadResult;
using JobResultStore = BlobStore;
}  // namespace dcp
#endif