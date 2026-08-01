/**
 * @file PluginExecutor.h
 * @brief Plugin Process 执行器抽象接口
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_EXECUTOR_H
#define DCP_PLUGINS_CORE_PLUGIN_EXECUTOR_H

#include <string>
#include <string_view>

#include "PluginTypes.h"

namespace dcp::plugin {

class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;
    virtual const PluginDescriptor& Descriptor() const noexcept = 0;
    virtual PluginExecuteResult Execute(std::string_view payloadJson) = 0;
    virtual bool Healthy(std::string& errorMessage) const = 0;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_EXECUTOR_H
