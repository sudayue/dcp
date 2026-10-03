#ifndef DCP_ACOUSTIC_DCP_JOB_CLIENT_H
#define DCP_ACOUSTIC_DCP_JOB_CLIENT_H

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include <httplib.h>

#include "dcp/acoustic/CalculationError.h"
#include "dcp/acoustic/ClientOptions.h"
#include "dcp/acoustic/TlResult.h"

namespace dcp::acoustic {
using CalculationDeadline = std::chrono::steady_clock::time_point;
struct JobSubmission
{
    RemoteJobInfo job;
    std::optional<CalculationError> failure;
};
struct JobSnapshot
{
    RemoteJobState state = RemoteJobState::kAccepted;
    std::optional<CalculationError> failure;
    std::string instanceId;
    std::size_t resultBytes = 0;
};
/** @brief SDK 私有 HTTP v2 客户端；每次调用有消息和时间预算，不重试提交或执行。 */
class DcpJobClient
{
public:
    explicit DcpJobClient(ClientOptions options);
    std::variant<ImplementationInfo, CalculationError> Discover(CalculationDeadline deadline);
    JobSubmission Submit(const ImplementationInfo& implementation, const std::string& taskId, std::string payload,
                         std::size_t maxResultBytes, CalculationDeadline deadline);
    std::variant<JobSnapshot, CalculationError> Poll(RemoteJobInfo& job, const ImplementationInfo& implementation,
                                                     CalculationDeadline deadline);
    std::variant<std::string, CalculationError> Download(const RemoteJobInfo& job,
                                                         const ImplementationInfo& implementation,
                                                         const JobSnapshot& snapshot, CalculationDeadline deadline);

private:
    struct HttpReply
    {
        int status = 0;
        std::string body;
        httplib::Headers headers;
    };
    std::variant<HttpReply, CalculationError> Call(const std::string& method, const std::string& path,
                                                   httplib::Headers headers, std::string body, std::size_t maxBytes,
                                                   CalculationDeadline deadline);
    ClientOptions m_options;
    std::unique_ptr<httplib::Client> m_client;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_DCP_JOB_CLIENT_H
