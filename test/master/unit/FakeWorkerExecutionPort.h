#ifndef DCP_TEST_MASTER_UNIT_FAKE_WORKER_EXECUTION_PORT_H
#define DCP_TEST_MASTER_UNIT_FAKE_WORKER_EXECUTION_PORT_H

#include <functional>

#include "Worker/WorkerExecutionPort.h"

namespace dcp {
namespace test {

class FakeWorkerExecutionPort final : public WorkerExecutionPort
{
public:
    RouteJobDispatchResult StartTask(const StartTaskCommand& command) override
    {
        ++startCount;
        lastStartCommand = command;
        if (beforeStartReturn) {
            beforeStartReturn(command);
        }
        return startResult;
    }

    RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) override
    {
        ++calculateCount;
        lastCalculateCommand = command;
        if (beforeCalculateReturn) {
            beforeCalculateReturn(command);
        }
        return calculateResult;
    }

    RefreshTaskResult GetTask(const GetTaskCommand& command) override
    {
        ++getCount;
        lastGetCommand = command;
        if (beforeGetReturn) {
            beforeGetReturn(command);
        }
        return refreshResult;
    }

    RouteJobDispatchResult startResult{dcp::v1::OPERATION_CODE_OK, "ok", WorkerCallFailureReason::kNone};
    RouteCalculationDispatchResult calculateResult;
    RefreshTaskResult refreshResult;
    std::function<void(const StartTaskCommand&)> beforeStartReturn;
    std::function<void(const CalculateTaskCommand&)> beforeCalculateReturn;
    std::function<void(const GetTaskCommand&)> beforeGetReturn;
    StartTaskCommand lastStartCommand;
    CalculateTaskCommand lastCalculateCommand;
    GetTaskCommand lastGetCommand;
    int startCount = 0;
    int calculateCount = 0;
    int getCount = 0;
};

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_MASTER_UNIT_FAKE_WORKER_EXECUTION_PORT_H
