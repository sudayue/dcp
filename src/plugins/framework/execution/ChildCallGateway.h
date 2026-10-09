/** @brief 子调用的数据发布、来源保活与结果直取协调。 */
#ifndef DCP_PLUGIN_EXECUTION_CHILD_CALL_GATEWAY_H
#define DCP_PLUGIN_EXECUTION_CHILD_CALL_GATEWAY_H

#include <memory>

#include "ExecutionTracker.h"
#include "infra/data/DataReadLease.h"
#include "infra/data/ProducerDataStore.h"
#include "plugins/framework/WorkflowContext.h"

namespace dcp::plugin {
class ChildCallGateway final
{
public:
    /** @brief 端口捕获通信所有者；不借用 App，不拥有父运行机制。 */
    ChildCallGateway(
        WorkflowInvokePort invoke, data::DataReadPort readData, std::shared_ptr<data::ProducerDataStore> store,
        std::shared_ptr<ExecutionTracker> executions
    );
    WorkflowCancellation Invoke(
        execution_contract::ExecutionInvocation invocation, execution_contract::ExecutionDone done
    ) const;
    execution_contract::ExecutionOutcome MaterializeResult(
        execution_contract::ExecutionOutcome outcome, const execution_contract::TaskScope& parent,
        data::DataTimePoint deadline
    ) const;

private:
    WorkflowInvokePort m_invoke;
    data::DataReadPort m_readData;
    std::shared_ptr<data::ProducerDataStore> m_store;
    std::shared_ptr<ExecutionTracker> m_executions;
};
}  // namespace dcp::plugin
#endif
