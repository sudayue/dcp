/** @brief 控制与执行角色的启动前借用端口；不暴露完整角色或RPC实现。 */
#ifndef DCP_PLATFORM_APPLICATION_EXECUTION_PORTS_H
#define DCP_PLATFORM_APPLICATION_EXECUTION_PORTS_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "execution/ExecutionTypes.h"
#include "node/NodeTypes.h"
#include "task/TaskPublication.h"
#include "transport/TaskStream.h"

namespace dcp {
/** @brief 同代本机执行的固定身份、容量和正式发布端口；全部借用覆盖整代真实排空。 */
struct LocalExecutionPorts
{
    NodeSessionIdentity identity;
    std::uint32_t capacity = 0;
    std::uint32_t computeCapacity = 0;
    LocalTaskExecutionPorts tasks;
    std::function<NodeTaskDeliverySnapshot()> deliverySnapshot;
};

/** @brief 同一控制端的登记、授权、退出报告和子调用能力；完整接线后才允许开放服务。 */
struct ExecutionControlPorts
{
    NodeSessionPorts registration;
    std::function<std::string()> controlIdentity;
    std::function<std::optional<
        execution_contract::
            ExecutionOutcome>(const execution_contract::ExecutionAssignment&, std::chrono::steady_clock::time_point&)>
        authorize;
    std::function<bool(const execution_contract::ExecutionState&, const std::string&)> report;
    std::function<std::variant<TaskRelay::Dispatch, TaskReport>(TaskStreamChildRequest)> prepareChildStream;
    std::function<bool(const std::string&, const std::string&)> cancelChild;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_EXECUTION_PORTS_H
