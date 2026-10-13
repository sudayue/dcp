#ifndef DCP_PLUGINS_ACOUSTIC_ACOUSTIC_EXECUTOR_H
#define DCP_PLUGINS_ACOUSTIC_ACOUSTIC_EXECUTOR_H

#include <string>

#include "contracts/PluginContract.h"
#include "plugins/framework/PluginExecutor.h"

namespace dcp::plugin {
/** @brief 内部断面求解，仅接收校验后的自有数据，不读取环境文件。 */
class AcousticSectionExecutor final : public PluginExecutor
{
public:
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;
};
}  // namespace dcp::plugin
#endif
