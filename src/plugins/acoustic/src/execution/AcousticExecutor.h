#ifndef DCP_PLUGINS_ACOUSTIC_ACOUSTIC_EXECUTOR_H
#define DCP_PLUGINS_ACOUSTIC_ACOUSTIC_EXECUTOR_H

#include <cstddef>

#include "contracts/PluginContract.h"
#include "plugins/framework/PluginExecutor.h"

namespace dcp::plugin {
/** @brief 内部断面求解，仅接收校验后的自有数据，不读取环境文件。 */
class AcousticSectionExecutor final : public PluginExecutor
{
public:
    /** @brief 独立叶总工作额度覆盖接收、解码、数值和最终编码；0部署值无效。 */
    explicit AcousticSectionExecutor(std::size_t maxWorkSize = 256 * 1024 * 1024);
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;

private:
    std::size_t m_maxWorkSize;
};
}  // namespace dcp::plugin
#endif
