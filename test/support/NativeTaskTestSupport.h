/** @brief 测试计算值到正式本地任务交付的适配；不参与生产调用或协议转换。 */
#ifndef DCP_TEST_SUPPORT_NATIVE_TASK_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_NATIVE_TASK_TEST_SUPPORT_H

#include <string>
#include <utility>

#include "infra/crypto/Sha256.h"
#include "transport/TaskExecution.h"

namespace dcp::test {
inline TaskOutcome DeliverTaskResult(
    execution_contract::ExecutionOutcome outcome, const TaskPayloadReceiverFactory& receive = {}
)
{
    if (!outcome.IsSucceeded()) {
        return {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)};
    }
    auto& success = std::get<execution_contract::ExecutionSuccess>(outcome.value);
    const auto encoding = success.result.Encoding();
    auto bytes = std::move(success.result).TakeBytes();
    if (!receive) {
        return TaskOutcome::Succeeded(
            encoding, payload::Payload(std::move(bytes)), std::move(outcome.message), std::move(success.receipt)
        );
    }
    auto begun = receive(encoding, bytes.size(), crypto::Sha256::Calculate(bytes));
    if (const auto* failure = std::get_if<storage::FileFailure>(&begun)) {
        return TaskOutcome::Failed(
            execution_contract::ExecutionCode::kInternal, failure->message,
            execution_contract::ExecutionFact::kUnspecified
        );
    }
    auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
    for (std::size_t offset = 0; offset < bytes.size(); offset += payload::kChunkBytes) {
        if (const auto failure = receiver.Write(std::string_view(bytes).substr(offset, payload::kChunkBytes))) {
            return TaskOutcome::Failed(
                execution_contract::ExecutionCode::kInternal, failure->message,
                execution_contract::ExecutionFact::kUnspecified
            );
        }
    }
    auto finished = receiver.Finish();
    if (const auto* failure = std::get_if<storage::FileFailure>(&finished)) {
        return TaskOutcome::Failed(
            execution_contract::ExecutionCode::kInternal, failure->message,
            execution_contract::ExecutionFact::kUnspecified
        );
    }
    return TaskOutcome::Succeeded(
        encoding, std::get<payload::Payload>(std::move(finished)), std::move(outcome.message),
        std::move(success.receipt)
    );
}
inline execution_contract::ExecutionDone TaskResultAdapter(TaskDone done, TaskPayloadReceiverFactory receive = {})
{
    return [done = std::move(done), receive = std::move(receive)](execution_contract::ExecutionOutcome result) mutable {
        done(DeliverTaskResult(std::move(result), receive));
    };
}
inline TaskReport DeliveredTaskReport(const execution_contract::ExecutionOutcome& outcome)
{
    if (const auto* success = std::get_if<execution_contract::ExecutionSuccess>(&outcome.value)) {
        return {
            TaskDelivered{success->result.Encoding(), success->result.ByteSize(), success->receipt}, outcome.message
        };
    }
    return {std::get<execution_contract::ExecutionFailure>(outcome.value), outcome.message};
}
inline TaskDone ExecutionResultAdapter(execution_contract::ExecutionDone done)
{
    return [done = std::move(done)](TaskOutcome outcome) mutable {
        if (auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
            auto bytes = std::move(success->result).TakeBytes(64 * 1024 * 1024);
            if (const auto* failure = std::get_if<storage::FileFailure>(&bytes)) {
                done(execution_contract::ExecutionOutcome::Failed(
                    execution_contract::ExecutionCode::kInternal, failure->message
                ));
                return;
            }
            done(execution_contract::ExecutionOutcome::Succeeded(
                {success->resultEncoding, std::get<std::string>(std::move(bytes))}, std::move(outcome.message),
                std::move(success->receipt)
            ));
        } else {
            done({std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)}
            );
        }
    };
}
}  // namespace dcp::test
#endif
