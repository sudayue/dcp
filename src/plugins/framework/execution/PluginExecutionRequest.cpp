#include "plugins/framework/api/PluginExecutionRequest.h"

#include <utility>

#include "RuntimeAdmission.h"
#include "infra/payload/Payload.h"

namespace dcp::plugin {
struct PluginExecutionRequest::Body
{
    std::shared_ptr<RuntimeAdmissionLease> admission;
    payload::Payload input;
};
PluginExecutionRequest::PluginExecutionRequest()
    : m_body(std::make_unique<Body>())
{
}
PluginExecutionRequest::PluginExecutionRequest(std::string id, std::string operationName, std::string input)
    : PluginExecutionRequest(std::move(id), std::move(operationName), std::move(input), {})
{
}
PluginExecutionRequest::PluginExecutionRequest(
    std::string id, std::string operationName, std::string input, memory::MemoryLease memory,
    std::shared_ptr<RuntimeAdmissionLease> admission
)
    : requestId(std::move(id))
    , operation(std::move(operationName))
    , m_body(std::make_unique<Body>(Body{std::move(admission), payload::Payload(std::move(input), std::move(memory))}))
{
}
PluginExecutionRequest::~PluginExecutionRequest() = default;
PluginExecutionRequest::PluginExecutionRequest(PluginExecutionRequest&&) noexcept = default;
PluginExecutionRequest& PluginExecutionRequest::operator=(PluginExecutionRequest&&) noexcept = default;
const std::string& PluginExecutionRequest::Input() const
{
    return m_body->input.MemoryBytes();
}
void PluginExecutionRequest::ReleaseInput() const noexcept
{
    if (m_body) {
        m_body->input.Release();
        m_body->admission.reset();
    }
}
payload::Payload PluginExecutionRequest::TakeInput() &&
{
    return std::move(m_body->input);
}
}  // namespace dcp::plugin
