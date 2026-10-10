#include "DataRpcCodec.h"
namespace dcp::data {
void WriteFailure(const DataFailure& failure, v6::DataError* error)
{
    error->set_message(failure.message);
    switch (failure.code) {
        case DataCode::kInvalidArgument:
            error->set_code(v6::DataError::INVALID_ARGUMENT);
            return;
        case DataCode::kNotFound:
            error->set_code(v6::DataError::NOT_FOUND);
            return;
        case DataCode::kNotReady:
            error->set_code(v6::DataError::NOT_READY);
            return;
        case DataCode::kCapacity:
            error->set_code(v6::DataError::CAPACITY);
            return;
        case DataCode::kClosed:
            error->set_code(v6::DataError::CLOSED);
            return;
        case DataCode::kCancelled:
            error->set_code(v6::DataError::CANCELLED);
            return;
        case DataCode::kTimeout:
            error->set_code(v6::DataError::TIMEOUT);
            return;
        case DataCode::kTransportFailure:
            error->set_code(v6::DataError::TRANSPORT_FAILURE);
            return;
        case DataCode::kInstanceMismatch:
            error->set_code(v6::DataError::INSTANCE_MISMATCH);
            return;
        case DataCode::kIntegrityFailure:
            error->set_code(v6::DataError::INTEGRITY_FAILURE);
            return;
        case DataCode::kStorageFailure:
            error->set_code(v6::DataError::STORAGE_FAILURE);
            return;
        case DataCode::kUnauthorized:
            error->set_code(v6::DataError::UNAUTHORIZED);
            return;
    }
    error->set_code(v6::DataError::STORAGE_FAILURE);
}
DataFailure ReadFailure(const v6::DataError& error)
{
    switch (error.code()) {
        case v6::DataError::INVALID_ARGUMENT:
            return {DataCode::kInvalidArgument, error.message()};
        case v6::DataError::NOT_FOUND:
            return {DataCode::kNotFound, error.message()};
        case v6::DataError::NOT_READY:
            return {DataCode::kNotReady, error.message()};
        case v6::DataError::CAPACITY:
            return {DataCode::kCapacity, error.message()};
        case v6::DataError::CLOSED:
            return {DataCode::kClosed, error.message()};
        case v6::DataError::CANCELLED:
            return {DataCode::kCancelled, error.message()};
        case v6::DataError::TIMEOUT:
            return {DataCode::kTimeout, error.message()};
        case v6::DataError::TRANSPORT_FAILURE:
            return {DataCode::kTransportFailure, error.message()};
        case v6::DataError::INSTANCE_MISMATCH:
            return {DataCode::kInstanceMismatch, error.message()};
        case v6::DataError::INTEGRITY_FAILURE:
            return {DataCode::kIntegrityFailure, error.message()};
        case v6::DataError::STORAGE_FAILURE:
            return {DataCode::kStorageFailure, error.message()};
        case v6::DataError::UNAUTHORIZED:
            return {DataCode::kUnauthorized, error.message()};
        default:
            return {DataCode::kTransportFailure, "数据响应错误分类未知"};
    }
}
DataFailure StorageFailure(const BlobFailure& failure)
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
