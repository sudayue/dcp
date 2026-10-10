#ifndef DCP_PLUGINS_ACOUSTIC_ACOUSTIC_EXECUTOR_H
#define DCP_PLUGINS_ACOUSTIC_ACOUSTIC_EXECUTOR_H

#include <string>

#include "plugins/framework/PluginDefinition.h"
#include "plugins/framework/PluginExecutor.h"

namespace dcp::plugin {
/** @brief 内部断面求解，仅接收校验后的自有数据，不读取环境文件。 */
class AcousticSectionExecutor final : public PluginExecutor
{
public:
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;
};
/** @brief 单一声学发布的完整双操作定义，实例启用子集由通用宿主冻结。 */
PluginDefinition AcousticDescriptor(std::string digest);
}  // namespace dcp::plugin
#endif