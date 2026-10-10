/** @brief 数据访问失败分类；不决定执行状态或任务生命周期。 */
#ifndef DCP_DATA_DATA_FAILURE_H
#define DCP_DATA_DATA_FAILURE_H

#include <string>

namespace dcp {
enum class BlobCode
{
    kNotFound,
    kNotReady,
    kCapacity,
    kDuplicate,
    kStorageError,
    kInvalidArgument
};
struct BlobFailure
{
    BlobCode code = BlobCode::kStorageError;
    std::string message;
};

}  // namespace dcp

namespace dcp::data {
enum class DataCode
{
    kInvalidArgument,
    kNotFound,
    kNotReady,
    kCapacity,
    kClosed,
    kCancelled,
    kTimeout,
    kTransportFailure,
    kInstanceMismatch,
    kIntegrityFailure,
    kStorageFailure,
    kUnauthorized,
};
struct DataFailure
{
    DataCode code = DataCode::kStorageFailure;
    std::string message;
};
/** @brief 将文件存储失败映射为数据访问失败，保留诊断；不决定执行终态。 */
DataFailure ToDataFailure(const BlobFailure& failure);
}  // namespace dcp::data

#endif  // DCP_DATA_DATA_FAILURE_H
