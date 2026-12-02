#include "PluginExecutionRequest.h"

#include <utility>

namespace dcp::plugin {
PluginExecutionRequest::PluginExecutionRequest() = default;
PluginExecutionRequest::PluginExecutionRequest(
    std::string id, std::string operationName, std::string input, PayloadEncoding selectedOutputEncoding
)
    : requestId(std::move(id))
    , operation(std::move(operationName))
    , selectedOutputEncoding(selectedOutputEncoding)
    , m_input(std::move(input))
{
}
PluginExecutionRequest::~PluginExecutionRequest() = default;
PluginExecutionRequest::PluginExecutionRequest(PluginExecutionRequest&&) noexcept = default;
PluginExecutionRequest& PluginExecutionRequest::operator=(PluginExecutionRequest&& other) noexcept
{
    if (this != &other) {
        ReleaseInput();
        requestId = std::move(other.requestId);
        operation = std::move(other.operation);
        selectedOutputEncoding = other.selectedOutputEncoding;
        m_inputLifetime = std::move(other.m_inputLifetime);
        m_input = std::move(other.m_input);
        m_nativeInput = std::move(other.m_nativeInput);
    }
    return *this;
}
const std::string& PluginExecutionRequest::Input() const
{
    return m_input;
}
void PluginExecutionRequest::ReleaseInput() const noexcept
{
    std::string{}.swap(m_input);
    m_nativeInput.reset();
    m_inputLifetime.reset();
}
}  // namespace dcp::plugin
