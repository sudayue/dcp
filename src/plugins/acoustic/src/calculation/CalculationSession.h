#ifndef DCP_PLUGINS_ACOUSTIC_CALCULATION_SESSION_H
#define DCP_PLUGINS_ACOUSTIC_CALCULATION_SESSION_H

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

#include "AcousticEnvironmentPreparer.h"
#include "AcousticWorkflow.h"
#include "acoustic/AcousticResultTypes.h"
#include "request/AcousticInput.h"

namespace dcp::plugin {
/** @brief 一次完整plan/task计算的拥有会话；业务闭包只在父activity借用，不交付给RPC回调。
 * 工况、Plan、Preparer创建后地址稳定，所有冻结来源保留至最终编码和交付复核。
 * 不管理DCP任务执行状态，不调用等待自身排空的Stop。
 */
class CalculationSession final
{
public:
    CalculationSession(
        const execution_contract::ExecutionRequest& request, acoustic_plugin::AcousticInput input,
        const acoustic_plugin::AcousticDataCatalog& catalog, PluginRelease target, AcousticWorkflowOptions options
    );
    ~CalculationSession();
    CalculationSession(const CalculationSession&) = delete;
    CalculationSession& operator=(const CalculationSession&) = delete;
    CalculationSession(CalculationSession&&) = delete;
    CalculationSession& operator=(CalculationSession&&) = delete;
    ExecutorOutcome Run(const WorkflowContext& context);

private:
    struct CaseWork;
    std::optional<CallFailure> InitializeCase(CaseWork& work, const WorkflowContext& context);
    std::optional<CallFailure> PrepareRoles(CaseWork& work, std::size_t directionIndex, const WorkflowContext& context);
    CallResult<PreparedChildCall> PrepareInput(CaseWork& work, std::size_t index, const WorkflowContext& context);
    std::optional<CallFailure> Consume(
        CaseWork& work, std::size_t index, execution_contract::ExecutionOutcome&& result, const WorkflowContext& context
    );
    std::optional<CallFailure> VerifyAll() const;
    std::optional<CallFailure> CheckStopped(const CaseWork& work, const WorkflowContext& context) const;
    std::optional<CallFailure> CheckCapacity(const CaseWork& work, std::size_t transientInput = 0) const;
    std::size_t InputMemorySize() const noexcept;
    std::size_t ResultMemorySize() const noexcept;
    CallFailure Remember(CallFailure failure);
    ExecutorOutcome Failed(CallFailure failure) const;

    acoustic_plugin::AcousticInput m_input;
    const acoustic_plugin::AcousticDataCatalog& m_catalog;
    PluginRelease m_target;
    AcousticWorkflowOptions m_options;
    std::size_t m_rootSize;
    environment::EnvironmentReader m_reader;
    std::optional<acoustic_plugin::EnvironmentOptions> m_environment;
    std::vector<std::unique_ptr<CaseWork>> m_cases;
    acoustic::CalculationResult m_output;
    std::optional<CallFailure> m_firstFailure;
    bool m_executionMayContinue = false;
    std::size_t m_planningSize = 0;
    std::size_t m_finalLimit = 0;
};
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_ACOUSTIC_CALCULATION_SESSION_H
