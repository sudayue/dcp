#ifndef DCP_PLUGINS_ACOUSTIC_ACOUSTIC_WORKFLOW_H
#define DCP_PLUGINS_ACOUSTIC_ACOUSTIC_WORKFLOW_H

#include <cstddef>

#include "AcousticDataCatalog.h"
#include "plugins/framework/WorkflowContext.h"

namespace dcp::plugin {
struct AcousticWorkflowOptions
{
    std::size_t maxCallWindow = 4;
    std::size_t maxInputMemorySize = 64 * 1024 * 1024;    ///< 单位：字节。
    std::size_t maxResultMemorySize = 256 * 1024 * 1024;  ///< 单位：字节。
};
/** @brief 完整计算：每方位准备一次，惰性Call/StopPending，按原槽位校验并合成。
 * 目录与发布在加载时冻结；每次调用独占Reader、数据身份和结果，不保存WorkflowContext借用。
 */
class AcousticWorkflow final : public PluginWorkflowExecutor
{
public:
    AcousticWorkflow(
        dcp::PluginRelease target, acoustic_plugin::AcousticDataCatalog catalog, AcousticWorkflowOptions options = {}
    );
    ExecutorOutcome ExecuteWorkflow(const execution_contract::ExecutionRequest& request, const WorkflowContext& context)
        override;

private:
    dcp::PluginRelease m_target;
    acoustic_plugin::AcousticDataCatalog m_catalog;
    AcousticWorkflowOptions m_options;
};
}  // namespace dcp::plugin
#endif
