#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_REQUEST_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_REQUEST_H

#include <memory>
#include <string>

#include "contracts/PluginContract.h"

namespace dcp::payload {
class Payload;
}

namespace dcp::plugin {
class RuntimeAdmissionLease;
/** @brief 作者执行栈拥有的原始输入；引用仅在 ReleaseInput 前有效，不允许异步借用。
 * ReleaseInput 在最后一次解析或外部 ABI 使用之后调用，同步释放正文和对应输入准入名额。
 */
class PluginExecutionRequest final
{
public:
    PluginExecutionRequest();
    PluginExecutionRequest(
        std::string id, std::string operationName, std::string input,
        std::shared_ptr<RuntimeAdmissionLease> admission = {},
        PayloadEncoding selectedOutputEncoding = PayloadEncoding::kUnspecified
    );
    ~PluginExecutionRequest();
    PluginExecutionRequest(PluginExecutionRequest&&) noexcept;
    PluginExecutionRequest& operator=(PluginExecutionRequest&&) noexcept;
    PluginExecutionRequest(const PluginExecutionRequest&) = delete;
    PluginExecutionRequest& operator=(const PluginExecutionRequest&) = delete;
    const std::string& Input() const;
    void ReleaseInput() const noexcept;
    payload::Payload TakeInput() &&;

    std::string requestId;
    std::string operation;
    /// 本次接纳前冻结的输出编码，业务必须生成此表示；不随操作默认值变化。
    PayloadEncoding selectedOutputEncoding = PayloadEncoding::kUnspecified;

private:
    struct Body;
    std::unique_ptr<Body> m_body;
};
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_REQUEST_H
