#ifndef DCP_TEST_SUPPORT_TASK_STREAM_TEST_PEER_H
#define DCP_TEST_SUPPORT_TASK_STREAM_TEST_PEER_H

#include <memory>
#include <utility>
#include <variant>

#include "transport/TaskStream.h"

namespace dcp::test {
class TaskStreamTestPeer
{
public:
    /** @brief 复用正式来源流的建流逻辑，由测试控制握手和正文开放的顺序。 */
    static std::shared_ptr<TaskStream::Session> CreateSource(
        TaskStream& streams, brpc::Controller& controller, TaskStreamContract contract, payload::Payload input,
        TaskStreamSourceCallbacks callbacks
    )
    {
        contract.request.inputSize = input.ByteSize();
        auto snapshot = std::make_shared<const TaskStream::RoleCallbacks>(
            std::in_place_type<TaskStreamSourceCallbacks>, std::move(callbacks)
        );
        return streams.CreateClient(controller, std::move(contract), std::move(input), std::move(snapshot));
    }
};
}  // namespace dcp::test
#endif
