/** @brief Plugin 注册的锁外探测与票号提交协调 */
#ifndef DCP_PLATFORM_RUNTIME_EXECUTION__PLUGIN_REGISTRATION_H
#define DCP_PLATFORM_RUNTIME_EXECUTION__PLUGIN_REGISTRATION_H
#include <functional>
#include <memory>

#include "core/execution/PluginTypes.h"

namespace dcp {
class PluginService;
using PluginProbeFunction = std::function<PluginProbeResult(const std::string&)>;
struct PluginRegistrationResult
{
    bool accepted = false;
    std::string message;
};
class PluginRegistration
{
public:
    PluginRegistration(PluginService& service, PluginProbeFunction probe);
    ~PluginRegistration();
    PluginRegistrationResult Register(const worker::RegisterPluginCommand& command);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif
