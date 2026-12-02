#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_NATIVE_INPUT_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_NATIVE_INPUT_H

#include "infra/payload/Payload.h"

namespace dcp::plugin {
/** @brief 可选宿主端口。接收信用由调用方先行预留，适配器提供正文存储。 */
class PluginNativeInput
{
public:
    virtual ~PluginNativeInput() = default;
    virtual bool HasNativeInput() const noexcept = 0;
    virtual payload::PayloadReceiver BeginNativeInput(std::size_t length) const = 0;
    virtual std::optional<storage::FileFailure> RestoreNativeInput(payload::Payload& input) const = 0;
};
}  // namespace dcp::plugin
#endif
