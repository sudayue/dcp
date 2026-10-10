/** @brief 插件执行边界对数据访问失败的业务分类；执行事实由调用场景决定。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_DATA_EXECUTION_FAILURE_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_DATA_EXECUTION_FAILURE_H

#include "contracts/ExecutionContract.h"
#include "data/DataFailure.h"

namespace dcp::plugin {
inline execution_contract::ExecutionCode ClassifyDataFailure(data::DataCode code) noexcept
{
    using execution_contract::ExecutionCode;
    switch (code) {
        case data::DataCode::kInvalidArgument:
            return ExecutionCode::kInvalidArgument;
        case data::DataCode::kCancelled:
            return ExecutionCode::kCancelled;
        case data::DataCode::kTimeout:
            return ExecutionCode::kTimeout;
        case data::DataCode::kTransportFailure:
            return ExecutionCode::kTransportFailure;
        case data::DataCode::kInstanceMismatch:
            return ExecutionCode::kInstanceMismatch;
        case data::DataCode::kIntegrityFailure:
            return ExecutionCode::kExecutionFailed;
        case data::DataCode::kUnauthorized:
            return ExecutionCode::kInternal;
        case data::DataCode::kNotFound:
        case data::DataCode::kNotReady:
        case data::DataCode::kCapacity:
        case data::DataCode::kClosed:
        case data::DataCode::kStorageFailure:
            return ExecutionCode::kUnavailable;
    }
    return ExecutionCode::kInternal;
}
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_DATA_EXECUTION_FAILURE_H
