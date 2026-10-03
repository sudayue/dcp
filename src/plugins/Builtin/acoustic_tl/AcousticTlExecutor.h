#ifndef DCP_ACOUSTIC_TL_EXECUTOR_H
#define DCP_ACOUSTIC_TL_EXECUTOR_H

#include <cstddef>
#include <string>

#include "common/Plugin/PluginDescriptor.h"
#include "plugin/PluginExecutor.h"

namespace dcp::plugin {
/** @brief 内置 TL 单断面同步执行器；独占一次输入，不读取环境文件。 */
class AcousticTlExecutor final : public PluginExecutor
{
public:
    execution_contract::ExecutionOutcome Execute(const ExecutionRequest& request,
                                                 const PluginExecutionContext& context) override;
};
/** @brief 以实际可执行文件摘要建立本实现的固定描述；不负责静态身份登记。 */
PluginDescriptor AcousticTlDescriptor(std::string digest);
}  // namespace dcp::plugin
#endif  // DCP_ACOUSTIC_TL_EXECUTOR_H
