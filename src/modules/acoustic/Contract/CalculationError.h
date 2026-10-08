#ifndef DCP_ACOUSTIC_CALCULATION_ERROR_H
#define DCP_ACOUSTIC_CALCULATION_ERROR_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dcp::acoustic {
enum class CalculationErrorCode
{
    kInvalidArgument,
    kConfiguration,
    kDataError,
    kCapacity,
    kBusy,
    kCallbackFailed,
    kTransport,
    kProtocol,
    kRemoteFailure,
    kTimeout,
    kResultExpired,
    kImplementationNotFound,
    kImplementationAmbiguous
};
enum class RemoteJobState
{
    kAccepted,
    kSucceeded,
    kFailed,
    kUnknown
};
/** @brief 已知任务或不确定提交；jobId 为空表示接纳回执未能确认。
 * @note executionMayContinue 表示服务端可能仍在执行，不表示已安全取消。
 */
struct RemoteJobInfo
{
    std::string taskId;
    std::string requestId;
    std::string jobId;
    RemoteJobState state = RemoteJobState::kUnknown;
    bool executionMayContinue = false;
};
/** @brief 首期失败不返回部分 TL 成功；保留首个失败、原错误码和收敛后的任务状态。 */
struct CalculationError
{
    CalculationError() = default;
    CalculationError(CalculationErrorCode inputCode, std::string inputMessage)
        : code(inputCode)
        , message(std::move(inputMessage))
    {
    }
    CalculationErrorCode code = CalculationErrorCode::kInvalidArgument;
    std::string message;
    std::optional<std::size_t> failedTaskIndex;
    std::optional<std::int64_t> externalCode;
    std::string diagnostics;
    std::size_t completedTasks = 0;
    bool executionMayContinue = false;
    std::vector<RemoteJobInfo> jobs;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_CALCULATION_ERROR_H
