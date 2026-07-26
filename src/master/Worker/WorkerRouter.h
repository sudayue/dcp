/**
 * @file WorkerRouter.h
 * @brief Master 侧 Worker 路由选择与固定目标调用
 */

#ifndef DCP_MASTER_WORKER_WORKER_ROUTER_H
#define DCP_MASTER_WORKER_WORKER_ROUTER_H

#include <string>

#include "WorkerDirectory.h"
#include "WorkerExecutionPort.h"

namespace dcp {

class WorkerSessionInvalidator;

using RouteCalculationResult = RouteCalculationDispatchResult;

/** @brief 将 Worker 选择策略与具体执行通道组合为无状态路由服务 */
class WorkerRouter
{
public:
    /** @brief 构造路由服务；两个依赖必须在本对象生命周期内保持有效 */
    WorkerRouter(WorkerDirectory& workerDirectory, WorkerExecutionPort& executionPort);

    /**
     * @brief 构造带会话失效收敛能力的生产路由服务
     * @param workerDirectory Worker Session 与路由目录
     * @param executionPort Worker 执行端口
     * @param sessionInvalidator Session 失效编排器
     */
    WorkerRouter(WorkerDirectory& workerDirectory, WorkerExecutionPort& executionPort,
                 WorkerSessionInvalidator& sessionInvalidator);

    WorkerRouter(const WorkerRouter&) = delete;
    WorkerRouter& operator=(const WorkerRouter&) = delete;

    /** @brief 为新任务选择支持 route_key 的 Worker */
    WorkerRouteSelectionResult ResolveRoute(const std::string& routeKey);

    /** @brief 选择 Worker 并执行同步计算 */
    RouteCalculationResult Calculate(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 向已固定的 Worker 分发任务，不重新选择目标 */
    RouteJobDispatchResult StartTask(const WorkerDispatchTarget& target, const std::string& jobId,
                                     const std::string& routeKey, const std::string& payloadJson);

    /** @brief 从已固定的 Worker 查询任务，不重新选择目标 */
    RefreshTaskResult GetTask(const WorkerDispatchTarget& target, const std::string& jobId);

    /** @brief 判断固定 Worker 会话是否仍可用 */
    bool IsWorkerAvailable(const WorkerDispatchTarget& target) const;

private:
    /**
     * @brief 仅在 Worker 明确报告实例不匹配时收敛目标 Session
     * @param failureReason Worker 调用的结构化失败原因
     * @param target 本次调用固定绑定的 Worker Session
     */
    void InvalidateOnInstanceMismatch(WorkerCallFailureReason failureReason, const WorkerDispatchTarget& target);

    WorkerDirectory& m_workerDirectory;
    WorkerExecutionPort& m_executionPort;
    WorkerSessionInvalidator* m_sessionInvalidator = nullptr;  ///< 可空仅用于不验证失效编排的窄单元测试
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_ROUTER_H
