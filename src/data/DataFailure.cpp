#include "DataFailure.h"

namespace dcp::data {
DataFailure ToDataFailure(const BlobFailure& failure)
{
    switch (failure.code) {
        case BlobCode::kNotFound:
            return {DataCode::kNotFound, failure.message};
        case BlobCode::kNotReady:
            return {DataCode::kNotReady, failure.message};
        case BlobCode::kCapacity:
            return {DataCode::kCapacity, failure.message};
        case BlobCode::kInvalidArgument:
            return {DataCode::kInvalidArgument, failure.message};
        case BlobCode::kDuplicate:
            return {DataCode::kInvalidArgument, failure.message};
        case BlobCode::kStorageError:
            return {DataCode::kStorageFailure, failure.message};
    }
    return {DataCode::kStorageFailure, "存储错误分类未知"};
}
}  // namespace dcp::data
