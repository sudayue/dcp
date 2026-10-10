/** @brief 数据访问失败分类；不决定执行状态或任务生命周期。 */
#ifndef DCP_DATA_DATA_FAILURE_H
#define DCP_DATA_DATA_FAILURE_H

#include <string>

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
}  // namespace dcp::data

#endif  // DCP_DATA_DATA_FAILURE_H
