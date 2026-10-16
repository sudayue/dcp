#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/ComputeRuntime.h"
#include "plugins/framework/execution/ExecutionTracker.h"
#include "plugins/framework/execution/WorkflowRuntime.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/NativeTaskTestSupport.h"

namespace {
using dcp::execution_contract::ExecutionSuccess;
using namespace std::chrono_literals;
using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionDone;
using BoundExecution = dcp::execution_contract::ChildInvocation;
using dcp::execution_contract::ExecutionCall;
using dcp::execution_contract::ExecutionOutcome;
using dcp::execution_contract::ExecutionRequest;
using dcp::plugin::CallFailurePolicy;
using dcp::plugin::CallOptions;
using dcp::plugin::ExecutorOutcome;
using dcp::plugin::PluginExecutionBudget;
using dcp::plugin::RuntimeActivity;
ExecutionOutcome Success(dcp::PayloadEncoding encoding, std::string bytes, std::string message = {})
{
    return ExecutionOutcome::Succeeded(
        encoding, std::move(bytes), std::move(message),
        {{"test.workflow", "1.0", std::string(64, 'a')}, "solve", "11111111-1111-4111-8111-111111111111"}
    );
}
ExecutionOutcome Success(std::string bytes, std::string message = {})
{
    return Success(dcp::execution_contract::PayloadEncoding::kJson, std::move(bytes), std::move(message));
}
ExecutorOutcome Candidate(ExecutionOutcome result)
{
    if (!result.IsSucceeded()) {
        return {
            std::get<dcp::execution_contract::ExecutionFailure>(std::move(result.value)), std::move(result.message)
        };
    }
    auto message = std::move(result.message);
    return ExecutorOutcome::Succeeded(std::move(result).TakeResultData(), std::move(message));
}
std::string Bytes(const ExecutorOutcome& result)
{
    return std::get<dcp::plugin::ExecutorSuccess>(result.value).result;
}

using dcp::plugin::WorkflowContext;
using dcp::plugin::WorkflowRuntime;

/** @brief 为测试拥有独立正文目录，接收工厂的最后一个借用结束后再清理。 */
struct WorkflowFiles
{
    std::filesystem::path directory =
        std::filesystem::temp_directory_path() / ("dcp-workflow-calls-" + dcp::GenerateUuidV4());
    std::unique_ptr<dcp::storage::FileStore> store;

    WorkflowFiles()
    {
        dcp::storage::FileStoreOptions options;
        options.directory = directory;
        options.minFreeSize = 0;
        store = std::make_unique<dcp::storage::FileStore>(options);
    }
    ~WorkflowFiles()
    {
        store.reset();
        std::filesystem::remove_all(directory);
    }
};

/** @brief 子调用桩继续使用业务字节，结果必须先通过正式接收工厂取得额度。 */
dcp::plugin::WorkflowRuntimeOptions WithChildCalls(
    std::function<dcp::plugin::WorkflowCancellation(BoundExecution, ExecutionDone)> invoke,
    dcp::plugin::WorkflowRuntimeOptions options = {}
)
{
    if (!options.files) {
        auto files = std::make_shared<WorkflowFiles>();
        options.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    }
    options.invokeTask = [invoke = std::move(invoke
                          )](dcp::execution_contract::ChildCallMetadata metadata, dcp::payload::Payload input,
                             std::chrono::steady_clock::time_point, dcp::TaskPayloadReceiverFactory receive,
                             dcp::TaskDone done) {
        auto bytes = std::move(input).TakeBytes(metadata.call.inputSize);
        if (const auto* failure = std::get_if<dcp::storage::FileFailure>(&bytes)) {
            throw std::runtime_error(failure->message);
        }
        BoundExecution invocation{
            std::move(metadata.call.selection.release),
            {std::move(metadata.call.requestId), std::move(metadata.call.selection.operation),
             metadata.call.inputEncoding, std::get<std::string>(std::move(bytes))},
            metadata.call.remainingTimeout,
            metadata.call.maxResultSize,
            std::move(metadata.callerTaskId),
            std::move(metadata.expectedNodeInstanceId),
            std::move(metadata.requesterInstanceId),
            std::move(metadata.callerPluginInstanceId),
            std::move(metadata.expectedControlInstanceId)
        };
        return invoke(std::move(invocation), dcp::test::TaskResultAdapter(std::move(done), std::move(receive)));
    };
    return options;
}

class Workflow final : public dcp::plugin::PluginWorkflowExecutor
{
public:
    using Handler = std::function<ExecutionOutcome(const ExecutionRequest&, const WorkflowContext&)>;
    explicit Workflow(Handler handler)
        : m_handler(std::move(handler))
    {
    }
    dcp::plugin::ExecutorOutcome ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext& context)
        override
    {
        return Candidate(m_handler(request, context));
    }

private:
    Handler m_handler;
};

class Compute final : public dcp::plugin::PluginExecutor
{
public:
    explicit Compute(std::function<ExecutionOutcome()> handler)
        : m_handler(std::move(handler))
    {
    }
    dcp::plugin::ExecutorOutcome Execute(const ExecutionRequest&, const dcp::plugin::PluginExecutionContext&) override
    {
        return Candidate(m_handler());
    }

private:
    std::function<ExecutionOutcome()> m_handler;
};

ExecutionRequest Request(std::string operation)
{
    ExecutionRequest request;
    request.operation = std::move(operation);
    request.requestId = "root";
    return request;
}

PluginExecutionBudget Budget()
{
    PluginExecutionBudget budget;
    budget.deadline = std::chrono::steady_clock::now() + 2s;
    budget.binding = dcp::execution_contract::ExecutionBinding{
        "test-parent", "test-root", "test-control", "test-node", "test-plugin"
    };
    return budget;
}

std::future<ExecutorOutcome> Submit(
    WorkflowRuntime& runtime, std::string operation, PluginExecutionBudget budget = Budget()
)
{
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    runtime.CalculateAsync(Request(std::move(operation)), std::move(budget), [promise](ExecutorOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    return result;
}

const dcp::PluginRelease kIntegerRelease{"test.integer", "1.0.0", std::string(64, 'a')};

TEST(WorkflowContextTest, PluginCallerPreservesRawBytesAndLeavesReleaseSelectionToPlatform)
{
    std::size_t calls = 0;
    WorkflowContext context(
        [&calls](std::vector<ExecutionCall> invocations, CallOptions options, WorkflowContext::CallObserver) {
            EXPECT_EQ(options.maxInFlight, 1U);
            EXPECT_EQ(invocations.size(), 1U);
            auto& invocation = invocations.front();
            EXPECT_EQ(invocation.target.pluginId, "test.raw");
            EXPECT_TRUE(invocation.target.version.empty());
            EXPECT_TRUE(invocation.target.packageDigest.empty());
            EXPECT_EQ(invocation.request.operation, "calculate");
            EXPECT_EQ(invocation.request.inputEncoding, dcp::PayloadEncoding::kUnspecified);
            EXPECT_EQ(invocation.request.inputData, std::string("a\0b", 3));
            EXPECT_EQ(invocation.maxResultSize, calls == 0 ? 8192U : 123U);
            ++calls;
            std::vector<ExecutionOutcome> outcomes;
            outcomes.push_back(Success("result"));
            return outcomes;
        },
        [] { return false; }, {}, {}, 8192
    );
    const auto caller = context.ForPlugin(std::string("test.raw"));
    EXPECT_TRUE(caller.Call("calculate", std::string("a\0b", 3)).IsSucceeded());
    EXPECT_TRUE(caller.Call("calculate", std::string("a\0b", 3), 123).IsSucceeded());
    EXPECT_EQ(calls, 2U);
}

TEST(WorkflowContextTest, LazyConsumerExceptionBecomesFailureAndDoesNotRetainResultBody)
{
    WorkflowContext context(
        [](std::vector<ExecutionCall>, CallOptions, WorkflowContext::CallObserver) {
            return std::vector<ExecutionOutcome>{};
        },
        [] { return false; }, {},
        [](std::size_t count, WorkflowContext::InputPreparer prepare, CallOptions,
           WorkflowContext::CallObserver consume) {
            EXPECT_EQ(count, 2U);
            auto prepared = prepare(0);
            EXPECT_TRUE(std::holds_alternative<WorkflowContext::PreparedInvocation>(prepared));
            EXPECT_EQ(std::get<WorkflowContext::PreparedInvocation>(prepared).invocation.maxResultSize, 123U);
            auto outcome = Success("owned-result");
            EXPECT_FALSE(consume(0, outcome));
            return std::vector<dcp::plugin::CallItemSummary>(count, dcp::plugin::CallNotDispatched{});
        }
    );
    const auto summary =
        context.ForPlugin(std::string("test.raw"))
            .Call(
                "calculate", 2,
                [](std::size_t) -> dcp::plugin::CallResult<std::string> { return std::string("parameters"); },
                [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                    throw std::runtime_error("业务消费失败");
                },
                CallOptions{2, CallFailurePolicy::kStopPending, 123}
            );
    ASSERT_EQ(summary.size(), 2U);
    const auto& failure = std::get<dcp::plugin::CallFailure>(summary[0]);
    EXPECT_EQ(failure.code, ExecutionCode::kExecutionFailed);
    EXPECT_NE(failure.message.find("业务消费失败"), std::string::npos);
    EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[1]));
}

TEST(WorkflowContextTest, BatchAndLazyCallsUseOnlyOptionsBudgetOrInheritParentAndRejectZero)
{
    std::size_t batchCalls = 0;
    std::size_t lazyCalls = 0;
    WorkflowContext context(
        [&batchCalls](std::vector<ExecutionCall> invocations, CallOptions, WorkflowContext::CallObserver) {
            EXPECT_EQ(invocations.size(), 2U);
            const auto expectedBudget = batchCalls == 0 ? 123U : 8192U;
            ++batchCalls;
            std::vector<ExecutionOutcome> outcomes;
            for (const auto& invocation : invocations) {
                EXPECT_EQ(invocation.maxResultSize, expectedBudget);
                outcomes.push_back(Success("子结果"));
            }
            return outcomes;
        },
        [] { return false; }, {},
        [&lazyCalls](
            std::size_t count, WorkflowContext::InputPreparer prepare, CallOptions,
            WorkflowContext::CallObserver consume
        ) {
            EXPECT_EQ(count, 2U);
            const auto expectedBudget = lazyCalls == 0 ? 123U : 8192U;
            ++lazyCalls;
            for (std::size_t index = 0; index < count; ++index) {
                auto prepared = prepare(index);
                EXPECT_TRUE(std::holds_alternative<WorkflowContext::PreparedInvocation>(prepared));
                const auto& invocation = std::get<WorkflowContext::PreparedInvocation>(prepared).invocation;
                EXPECT_EQ(invocation.maxResultSize, expectedBudget);
                auto output = Success("子结果");
                EXPECT_TRUE(consume(index, output));
            }
            return std::vector<dcp::plugin::CallItemSummary>(count, dcp::plugin::CallNotDispatched{});
        },
        8192
    );
    const auto caller = context.ForPlugin("test.raw");
    const CallOptions explicitBudget{2, CallFailurePolicy::kCollectAll, 123};
    const CallOptions inheritedBudget{2, CallFailurePolicy::kCollectAll};
    const CallOptions zeroBudget{2, CallFailurePolicy::kCollectAll, 0};
    EXPECT_EQ(caller.Call("calculate", std::vector<std::string>{"first", "second"}, explicitBudget).size(), 2U);
    EXPECT_EQ(caller.Call("calculate", std::vector<std::string>{"first", "second"}, inheritedBudget).size(), 2U);
    EXPECT_THROW(
        caller.Call("calculate", std::vector<std::string>{"first", "second"}, zeroBudget), std::invalid_argument
    );

    const auto prepare = [](std::size_t) -> dcp::plugin::CallResult<std::string> { return std::string("参数"); };
    const auto consume = [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
        return std::nullopt;
    };
    EXPECT_EQ(caller.Call("calculate", 2, prepare, consume, explicitBudget).size(), 2U);
    EXPECT_EQ(caller.Call("calculate", 2, prepare, consume, inheritedBudget).size(), 2U);
    EXPECT_THROW(caller.Call("calculate", 2, prepare, consume, zeroBudget), std::invalid_argument);
    EXPECT_EQ(batchCalls, 2U);
    EXPECT_EQ(lazyCalls, 2U);
}

TEST(WorkflowContextTest, PreparedChildOwnsRawBytesAndPreservesMissingTimeoutDefault)
{
    std::vector<std::uint64_t> remaining;
    WorkflowContext context(
        [&remaining](std::vector<ExecutionCall> inputs, CallOptions, WorkflowContext::CallObserver) {
            EXPECT_EQ(inputs.size(), 1U);
            EXPECT_EQ(inputs.front().request.inputData, std::string("a\0b", 3));
            remaining.push_back(inputs.front().remainingTimeout);
            std::vector<ExecutionOutcome> outcomes;
            outcomes.push_back(Success("完成"));
            return outcomes;
        },
        [] { return false; }, {}
    );
    const auto caller = context.ForPlugin("test.raw");
    EXPECT_TRUE(caller.Call("solve", dcp::plugin::PreparedChildCall{std::string("a\0b", 3), 321}).IsSucceeded());
    EXPECT_TRUE(caller.Call("solve", dcp::plugin::PreparedChildCall{std::string("a\0b", 3), std::nullopt}).IsSucceeded()
    );
    EXPECT_THROW(caller.Call("solve", dcp::plugin::PreparedChildCall{"无效期限", 0}), std::invalid_argument);
    EXPECT_EQ(remaining, (std::vector<std::uint64_t>{321, 120000}));
}

TEST(WorkflowContextTest, LazyBridgeDistinguishesExplicitDefaultTimeoutFromMissingTimeout)
{
    WorkflowContext context(
        [](std::vector<ExecutionCall>, CallOptions, WorkflowContext::CallObserver) {
            return std::vector<ExecutionOutcome>{};
        },
        [] { return false; }, {},
        [](std::size_t count, WorkflowContext::InputPreparer prepare, CallOptions,
           WorkflowContext::CallObserver consume) {
            EXPECT_EQ(count, 2U);
            for (std::size_t index = 0; index < count; ++index) {
                auto input = prepare(index);
                const auto& value = std::get<WorkflowContext::PreparedInvocation>(input);
                EXPECT_EQ(value.remainingTimeout.has_value(), index == 0);
                EXPECT_EQ(value.invocation.remainingTimeout, 120000U);
                EXPECT_EQ(value.invocation.maxResultSize, 123U);
                auto output = Success("完成");
                EXPECT_TRUE(consume(index, output));
            }
            return std::vector<dcp::plugin::CallItemSummary>(count, dcp::plugin::CallNotDispatched{});
        }
    );
    const auto summary =
        context.ForPlugin("test.raw")
            .Call(
                "solve", 2,
                [](std::size_t index) -> dcp::plugin::CallResult<dcp::plugin::PreparedChildCall> {
                    std::optional<std::uint64_t> timeout;
                    if (index == 0) {
                        timeout = 120000;
                    }
                    return dcp::plugin::PreparedChildCall{"输入", timeout};
                },
                [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> { return std::nullopt; },
                CallOptions{4, CallFailurePolicy::kStopPending, 123}
            );
    EXPECT_EQ(summary.size(), 2U);
    for (const auto& item : summary) {
        EXPECT_TRUE(std::holds_alternative<dcp::execution_contract::ExecutionReceipt>(item));
    }
}

struct PreparedDeadlineObservation
{
    std::vector<std::chrono::steady_clock::time_point> deadlines;
    std::vector<std::uint64_t> remaining;
    std::vector<dcp::plugin::CallItemSummary> items;
};

PreparedDeadlineObservation ObservePreparedDeadlines(
    dcp::plugin::PluginCaller::PreparedInputPreparer prepare, PluginExecutionBudget budget = Budget(),
    CallFailurePolicy failurePolicy = CallFailurePolicy::kStopPending
)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-prepared-deadline-" + dcp::GenerateUuidV4());
    struct Cleanup
    {
        std::filesystem::path directory;
        ~Cleanup() { std::filesystem::remove_all(directory); }
    } cleanup{directory};
    dcp::storage::FileStoreOptions fileOptions;
    fileOptions.directory = directory;
    fileOptions.minFreeSize = 0;
    dcp::plugin::WorkflowRuntimeOptions options;
    options.files = std::make_shared<dcp::storage::FileStore>(fileOptions);
    PreparedDeadlineObservation observation;
    options.invokeTask = [&observation](
                             dcp::execution_contract::ChildCallMetadata metadata, dcp::payload::Payload,
                             std::chrono::steady_clock::time_point deadline, dcp::TaskPayloadReceiverFactory receive,
                             dcp::TaskDone done
                         ) {
        observation.deadlines.push_back(deadline);
        observation.remaining.push_back(metadata.call.remainingTimeout);
        done(dcp::test::DeliverTaskResult(Success("子结果"), receive));
        return dcp::plugin::WorkflowCancellation{};
    };
    auto handler =
        std::make_unique<Workflow>([&observation, prepare = std::move(prepare),
                                    failurePolicy](const ExecutionRequest&, const WorkflowContext& context) mutable {
            auto summary = context.ForPlugin("test.workflow")
                               .Call(
                                   "solve", 2, std::move(prepare),
                                   [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                                       return std::nullopt;
                                   },
                                   CallOptions{2, failurePolicy}
                               );
            observation.items = std::move(summary);
            return Success("完成");
        });
    WorkflowRuntime runtime(std::move(handler), std::make_shared<RuntimeActivity>(1), options);
    auto result = Submit(runtime, "prepared-deadline", std::move(budget));
    if (result.wait_for(2s) != std::future_status::ready) {
        throw std::runtime_error("期限回归未在父任务期限内完成");
    }
    EXPECT_TRUE(result.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
    return observation;
}

TEST(WorkflowRuntimeTest, PreparedWindowTimeDoesNotRenewFirstLeafDeadline)
{
    std::chrono::steady_clock::time_point secondStarted;
    const auto result = ObservePreparedDeadlines(
        [&secondStarted](std::size_t index) -> dcp::plugin::CallResult<dcp::plugin::PreparedChildCall> {
            if (index == 1) {
                secondStarted = std::chrono::steady_clock::now();
                std::this_thread::sleep_for(60ms);
            }
            return dcp::plugin::PreparedChildCall{std::to_string(index), 1000};
        }
    );
    ASSERT_EQ(result.deadlines.size(), 2U);
    EXPECT_LE(result.deadlines[0], secondStarted + 1000ms);
    EXPECT_LT(result.remaining[0], 950U);
    EXPECT_GT(result.deadlines[1], result.deadlines[0]);
}

TEST(WorkflowRuntimeTest, PreparedDeadlineExhaustedBeforeDispatchDoesNotInvokeOrContinuePending)
{
    const auto result =
        ObservePreparedDeadlines([](std::size_t index) -> dcp::plugin::CallResult<dcp::plugin::PreparedChildCall> {
            if (index == 1) {
                std::this_thread::sleep_for(20ms);
            }
            return dcp::plugin::PreparedChildCall{std::to_string(index), 5};
        });
    EXPECT_TRUE(result.deadlines.empty());
    ASSERT_EQ(result.items.size(), 2U);
    ASSERT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(result.items[0]));
    EXPECT_EQ(std::get<dcp::plugin::CallFailure>(result.items[0]).code, ExecutionCode::kTimeout);
    EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(result.items[1]));
}

TEST(WorkflowRuntimeTest, CollectAllDispatchesLaterPreparedLeafAfterFirstDeadlineExpires)
{
    const auto result = ObservePreparedDeadlines(
        [](std::size_t index) -> dcp::plugin::CallResult<dcp::plugin::PreparedChildCall> {
            if (index == 0) {
                return dcp::plugin::PreparedChildCall{"首项", 5};
            }
            std::this_thread::sleep_for(20ms);
            return dcp::plugin::PreparedChildCall{"后项", 1000};
        },
        Budget(), CallFailurePolicy::kCollectAll
    );
    ASSERT_EQ(result.deadlines.size(), 1U);
    ASSERT_EQ(result.items.size(), 2U);
    ASSERT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(result.items[0]));
    EXPECT_EQ(std::get<dcp::plugin::CallFailure>(result.items[0]).code, ExecutionCode::kTimeout);
    EXPECT_TRUE(std::holds_alternative<dcp::execution_contract::ExecutionReceipt>(result.items[1]));
}

TEST(WorkflowRuntimeTest, PreparedLeafDeadlineCannotExceedShorterParentDeadline)
{
    auto budget = Budget();
    const auto parentDeadline = budget.deadline;
    const auto result = ObservePreparedDeadlines(
        [](std::size_t index) -> dcp::plugin::CallResult<dcp::plugin::PreparedChildCall> {
            return dcp::plugin::PreparedChildCall{std::to_string(index), std::numeric_limits<std::uint64_t>::max()};
        },
        budget
    );
    ASSERT_EQ(result.deadlines.size(), 2U);
    for (const auto deadline : result.deadlines) {
        EXPECT_LE(deadline, parentDeadline);
    }
}

TEST(WorkflowRuntimeTest, MissingPreparedTimeoutKeepsDispatchDefaultAfterSlowPreparation)
{
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 130s;
    std::chrono::steady_clock::time_point secondFinished;
    const auto result = ObservePreparedDeadlines(
        [&secondFinished](std::size_t index) -> dcp::plugin::CallResult<dcp::plugin::PreparedChildCall> {
            if (index == 1) {
                std::this_thread::sleep_for(30ms);
                secondFinished = std::chrono::steady_clock::now();
            }
            return dcp::plugin::PreparedChildCall{std::to_string(index), std::nullopt};
        },
        budget
    );
    ASSERT_EQ(result.deadlines.size(), 2U);
    EXPECT_GE(result.deadlines[0], secondFinished + 120s);
    EXPECT_EQ(result.remaining, (std::vector<std::uint64_t>{120000, 120000}));
}

TEST(WorkflowRuntimeTest, InlineFailureKeepsPreparedUnsentItemNotDispatched)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::size_t issued = 0;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const auto summary =
            context.ForPlugin(std::string("test.integer"))
                .Call(
                    "double", 2,
                    [](std::size_t index) -> dcp::plugin::CallResult<std::string> { return std::to_string(index + 1); },
                    [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                        return std::nullopt;
                    },
                    CallOptions{2, CallFailurePolicy::kStopPending}
                );
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary[0]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[1]));
        return Success("完成");
    });
    WorkflowRuntime runtime(
        std::move(handler), gate,
        WithChildCalls(
            [&](BoundExecution, ExecutionDone done) {
                ++issued;
                done(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "首项失败"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    EXPECT_TRUE(Submit(runtime, "inline-failure").get().IsSucceeded());
    EXPECT_EQ(issued, 1U);
}

TEST(WorkflowRuntimeTest, LazyCallStopsPreparationAtFirstConsumptionFailure)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::vector<int> prepared;
    std::vector<std::size_t> consumed;
    std::size_t issued = 0;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const std::vector<int> workItems{1, 2, 3, 4, 5, 6};
        const auto summary =
            context.ForPlugin(std::string("test.integer"))
                .Call(
                    "double", workItems.size(),
                    [&](std::size_t index) -> dcp::plugin::CallResult<std::string> {
                        EXPECT_EQ(gate->Active(), 1U);
                        const auto value = workItems[index];
                        prepared.push_back(value);
                        return std::to_string(value);
                    },
                    [&](std::size_t index, ExecutionOutcome&& result) -> std::optional<dcp::plugin::CallFailure> {
                        EXPECT_EQ(gate->Active(), 1U);
                        consumed.push_back(index);
                        if (index == 1) {
                            return dcp::plugin::CallFailure{ExecutionCode::kExecutionFailed, "物理校验失败", {}};
                        }
                        EXPECT_TRUE(result.IsSucceeded());
                        return std::nullopt;
                    },
                    CallOptions{2, CallFailurePolicy::kStopPending}
                );
        EXPECT_EQ(prepared, (std::vector<int>{1, 2}));
        EXPECT_EQ(consumed, (std::vector<std::size_t>{0, 1}));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary[1]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[2]));
        return Success("完成");
    });
    WorkflowRuntime runtime(
        std::move(handler), gate,
        WithChildCalls(
            [&](BoundExecution invocation, ExecutionDone done) {
                EXPECT_EQ(gate->Active(), 0U);
                ++issued;
                const int value = std::stoi(invocation.request.inputData);
                done(ExecutionOutcome::Succeeded(
                    dcp::execution_contract::PayloadEncoding::kJson, std::to_string(value * 2), {},
                    dcp::execution_contract::ExecutionReceipt{
                        kIntegerRelease, "double", "11111111-1111-4111-8111-111111111111"
                    }
                ));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    EXPECT_TRUE(Submit(runtime, "lazy").get().IsSucceeded());
    EXPECT_EQ(issued, 2U);
}

TEST(WorkflowRuntimeTest, LazyPreparationReservesBytesBeforeNextItemAndRollsBackFirstFailure)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto admission = std::make_shared<dcp::plugin::RuntimeAdmission>(16, 8);
    std::size_t prepared = 0;
    std::size_t dispatched = 0;
    dcp::plugin::WorkflowRuntimeOptions options;
    options.admission = admission;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const auto summary = context.ForPlugin(std::string("test.integer"))
                                 .Call(
                                     "double", 4,
                                     [&](std::size_t) -> dcp::plugin::CallResult<std::string> {
                                         EXPECT_EQ(admission->Snapshot().inputSize, prepared * 3);
                                         ++prepared;
                                         return std::string("123");
                                     },
                                     [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                                         return std::nullopt;
                                     }
                                 );
        EXPECT_EQ(prepared, 3U);
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[0]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary[2]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[3]));
        EXPECT_EQ(admission->Snapshot().inputSize, 0U);
        return Success("rollback");
    });
    WorkflowRuntime runtime(
        std::move(handler), gate,
        WithChildCalls(
            [&](BoundExecution, ExecutionDone) {
                ++dispatched;
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    auto result = Submit(runtime, "lazy");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(dispatched, 0U);
}

TEST(WorkflowRuntimeTest, LazyCollectAllPreservesOutOfOrderReceiptsWithoutAccumulatingResultBytes)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::vector<std::pair<int, ExecutionDone>> pending;
    std::size_t issued = 0;
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxBatchResultSize = 2;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        std::vector<int> values(6, 0);
        const auto summary =
            context.ForPlugin(std::string("test.integer"))
                .Call(
                    "double", 6,
                    [](std::size_t index) -> dcp::plugin::CallResult<std::string> {
                        const auto value = index + 1;
                        if (value == 3) {
                            return dcp::plugin::CallFailure{ExecutionCode::kInvalidArgument, "准备拒绝", {}};
                        }
                        return std::to_string(value);
                    },
                    [&](std::size_t index, ExecutionOutcome&& result) -> std::optional<dcp::plugin::CallFailure> {
                        EXPECT_EQ(gate->Active(), 1U);
                        const auto& completed = std::get<ExecutionSuccess>(result.value);
                        EXPECT_EQ(
                            completed.receipt.pluginInstanceId,
                            "11111111-1111-4111-8111-11111111111" + std::to_string(index + 1)
                        );
                        values[index] = std::stoi(completed.resultData);
                        return std::nullopt;
                    },
                    {2, CallFailurePolicy::kCollectAll}
                );
        EXPECT_EQ(values, (std::vector<int>{1, 2, 0, 4, 5, 6}));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary[2]));
        EXPECT_TRUE(std::holds_alternative<dcp::execution_contract::ExecutionReceipt>(summary[5]));
        return Success("ordered");
    });
    WorkflowRuntime runtime(
        std::move(handler), gate,
        WithChildCalls(
            [&](BoundExecution invocation, ExecutionDone done) {
                EXPECT_EQ(gate->Active(), 0U);
                const auto value = std::stoi(invocation.request.inputData);
                ++issued;
                pending.emplace_back(value, std::move(done));
                if (pending.size() == 2 || value == 4) {
                    while (!pending.empty()) {
                        auto item = std::move(pending.back());
                        pending.pop_back();
                        item.second(ExecutionOutcome::Succeeded(
                            dcp::execution_contract::PayloadEncoding::kJson, std::to_string(item.first), {},
                            dcp::execution_contract::ExecutionReceipt{
                                kIntegerRelease, "double",
                                "11111111-1111-4111-8111-11111111111" + std::to_string(item.first)
                            }
                        ));
                    }
                }
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    auto result = Submit(runtime, "lazy");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(issued, 5U);
}

TEST(WorkflowRuntimeTest, LazyCallTerminationDoesNotLendStackCallbacksToLateReply)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    std::atomic<int> consumed{0};
    std::atomic<int> cancelled{0};
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const std::vector<int> stackItems{1, 2};
        context.ForPlugin(std::string("test.integer"))
            .Call(
                "double", stackItems.size(),
                [&](std::size_t index) -> dcp::plugin::CallResult<std::string> {
                    return std::to_string(stackItems[index]);
                },
                [&](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                    ++consumed;
                    return std::nullopt;
                },
                {1, CallFailurePolicy::kStopPending}
            );
        return Success("unexpected");
    });
    WorkflowRuntime runtime(
        std::move(handler), gate,
        WithChildCalls(
            [callback, &cancelled](BoundExecution, ExecutionDone done) {
                callback->set_value(std::move(done));
                return dcp::plugin::WorkflowCancellation{[&cancelled] { ++cancelled; }};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 50ms;
    auto result = Submit(runtime, "lazy", budget);
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(cancelled.load(), 1);
    late(Success("late"));
    late = {};
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(consumed.load(), 0);
}

TEST(WorkflowRuntimeTest, ResultReceptionBeforeActivityResumeRetainsZeroByteTaskTail)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    auto tracker = std::make_shared<dcp::plugin::ExecutionTracker>();
    const std::string taskId = dcp::GenerateUuidV4();
    std::promise<void> entered;
    auto transportEntered = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<std::function<void()>> submitted;
    auto callback = submitted.get_future();
    dcp::plugin::WorkflowRuntimeOptions options;
    auto files = std::make_shared<WorkflowFiles>();
    options.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    options.invokeTask = [activity, &entered, released, &submitted](
                             dcp::execution_contract::ChildCallMetadata, dcp::payload::Payload input,
                             std::chrono::steady_clock::time_point, dcp::TaskPayloadReceiverFactory receive,
                             dcp::TaskDone done
                         ) {
        EXPECT_EQ(input.ByteSize(), 0U);
        submitted.set_value([activity, &entered, released, receive = std::move(receive), done = std::move(done)] {
            EXPECT_EQ(activity->Active(), 0U);
            auto result = dcp::test::DeliverTaskResult(Success("data"), receive);
            EXPECT_TRUE(result.IsSucceeded());
            entered.set_value();
            released.wait();
            done(std::move(result));
        });
        return dcp::plugin::WorkflowCancellation{};
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("compute", std::string{});
        }),
        activity, options
    );
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 100ms;
    budget.executionLease = tracker->Admit(taskId);
    auto request = Request("root");
    std::promise<ExecutorOutcome> complete;
    auto finished = complete.get_future();
    runtime.CalculateAsync(std::move(request), std::move(budget), [&complete](ExecutorOutcome result) {
        complete.set_value(std::move(result));
    });
    ASSERT_EQ(callback.wait_for(2s), std::future_status::ready);
    auto receiver = std::async(std::launch::async, callback.get());
    ASSERT_EQ(transportEntered.wait_for(2s), std::future_status::ready);
    ASSERT_EQ(finished.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(finished.get().Code(), ExecutionCode::kTimeout);
    const auto before = tracker->Find(taskId);
    ASSERT_TRUE(before);
    if (!before) {
        release.set_value();
        receiver.get();
        return;
    }
    EXPECT_EQ(before->phase, dcp::execution_contract::ExecutionPhase::kReturned);
    release.set_value();
    receiver.get();
    const auto after = tracker->Find(taskId);
    ASSERT_TRUE(after);
    if (!after) {
        return;
    }
    EXPECT_EQ(after->phase, dcp::execution_contract::ExecutionPhase::kDrained);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(WorkflowRuntimeTest, NestedSameInstanceWithOneActivity)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    dcp::plugin::ComputeRuntimeOptions options;
    options.activity = gate;
    options.executionTimeout = 0ms;
    dcp::plugin::ComputeRuntime compute(
        std::make_unique<Compute>([gate] {
            EXPECT_EQ(gate->Active(), 1U);
            return Success("leaf");
        }),
        options
    );
    WorkflowRuntime* current = nullptr;
    auto handler = std::make_unique<Workflow>([gate](const ExecutionRequest& request, const WorkflowContext& context) {
        EXPECT_EQ(gate->Active(), 1U);
        std::string child = "compute";
        if (request.operation == "root") {
            child = "nested";
        }
        auto result = context.ForPlugin(std::string("test.workflow")).Call(child, std::string{});
        EXPECT_EQ(gate->Active(), 1U);
        return result;
    });
    WorkflowRuntime runtime(
        std::move(handler), gate,
        WithChildCalls(
            [&compute, &current](BoundExecution invocation, ExecutionDone done) {
                // 模拟控制端在根冻结目录中将逻辑插件选择为正式发布。
                invocation.target = {"test.workflow", "1.0", std::string(64, 'a')};
                auto budget = Budget();
                budget.deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(invocation.remainingTimeout);
                if (invocation.request.operation == "compute") {
                    const auto selection = dcp::execution_contract::MakePluginSelection(invocation);
                    compute.CalculateAsync(
                        std::move(invocation.request), std::move(budget),
                        [done = std::move(done), selection](ExecutorOutcome result) mutable {
                            done(dcp::test::CompleteExecutorResult(
                                std::move(result), selection, dcp::PayloadEncoding::kJson,
                                "11111111-1111-4111-8111-111111111111"
                            ));
                        }
                    );
                } else {
                    const auto selection = dcp::execution_contract::MakePluginSelection(invocation);
                    current->CalculateAsync(
                        std::move(invocation.request), std::move(budget),
                        [done = std::move(done), selection](ExecutorOutcome result) mutable {
                            done(dcp::test::CompleteExecutorResult(
                                std::move(result), selection, dcp::PayloadEncoding::kJson,
                                "11111111-1111-4111-8111-111111111111"
                            ));
                        }
                    );
                }
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    current = &runtime;
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(Bytes(result.get()), "leaf");
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    compute.Stop();
    EXPECT_EQ(gate->Active(), 0U);
    EXPECT_EQ(runtime.Snapshot().liveSessions, 0U);
}

TEST(WorkflowRuntimeTest, ActivityStopQueryRunsOutsideGateLock)
{
    RuntimeActivity gate(1);
    ASSERT_TRUE(gate.Enter([&gate] {
        EXPECT_EQ(gate.Active(), 0U);
        return false;
    }));
    EXPECT_FALSE(gate.Enter([&gate] {
        EXPECT_EQ(gate.Active(), 1U);
        return true;
    }));
    EXPECT_EQ(gate.Active(), 1U);
    gate.Leave();
    EXPECT_EQ(gate.Active(), 0U);
}

TEST(WorkflowRuntimeTest, ChildCallerBindingComesFromCurrentSession)
{
    const std::string taskId = "current-taskId";
    auto seen = std::make_shared<std::promise<std::string>>();
    auto actualCaller = seen->get_future();
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("child", std::string{});
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [seen](BoundExecution invocation, ExecutionDone done) {
                seen->set_value(invocation.callerTaskId);
                done(Success("bound"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    auto budget = Budget();
    if (!budget.binding.has_value()) {
        FAIL() << "工作流测试预算缺少执行绑定";
    }
    budget.binding->taskId = taskId;
    runtime.CalculateAsync(std::move(request), std::move(budget), [promise](ExecutorOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    ASSERT_EQ(actualCaller.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(actualCaller.get(), "current-taskId");
}

TEST(WorkflowRuntimeTest, InlineCompletionAndChildFailureAreOrdinaryResults)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("missing", std::string{});
            EXPECT_EQ(result.Code(), ExecutionCode::kNotFound);
            context.ReportProgress({"处理子错误", 1, 1});
            return Success("handled");
        }),
        gate,
        WithChildCalls(
            [](BoundExecution, ExecutionDone done) {
                done(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "子操作不存在"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(Bytes(result.get()), "handled");
}

TEST(WorkflowRuntimeTest, CollectionCallUsesSingleInvokeAndPreservesInputOrder)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto completions = std::make_shared<std::vector<ExecutionDone>>();
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto results =
                context.ForPlugin(std::string("test.workflow"))
                    .Call("child", std::vector<std::string>(3), CallOptions{3, CallFailurePolicy::kCollectAll});
            EXPECT_EQ(results.size(), 3U);
            EXPECT_EQ(std::get<ExecutionSuccess>(results[0].value).resultData, "0");
            EXPECT_EQ(std::get<ExecutionSuccess>(results[1].value).resultData, "1");
            EXPECT_EQ(std::get<ExecutionSuccess>(results[2].value).resultData, "2");
            return Success("ordered");
        }),
        gate,
        WithChildCalls(
            [completions, gate](BoundExecution, ExecutionDone done) {
                EXPECT_EQ(gate->Active(), 0U);
                completions->push_back(std::move(done));
                if (completions->size() == 3) {
                    for (std::size_t index = 3; index > 0; --index) {
                        (*completions)[index - 1](Success(std::to_string(index - 1)));
                    }
                }
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(Bytes(result.get()), "ordered");
}

TEST(WorkflowRuntimeTest, StopPendingDoesNotSubmitAfterInlineFailure)
{
    auto calls = std::make_shared<std::atomic<std::size_t>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto results =
                context.ForPlugin(std::string("test.workflow"))
                    .Call("child", std::vector<std::string>(5), CallOptions{4, CallFailurePolicy::kStopPending});
            EXPECT_EQ(results.size(), 5U);
            EXPECT_EQ(results[0].Code(), ExecutionCode::kExecutionFailed);
            EXPECT_EQ(results[1].Code(), ExecutionCode::kNotDispatched);
            return Success("stopped");
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [calls](BoundExecution, ExecutionDone done) {
                ++*calls;
                done(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "物理结果非法"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(calls->load(), 1U);
}

TEST(WorkflowRuntimeTest, SessionExhaustionRejectsNestedCallWithoutDeadlock)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxLiveSessions = 1;
    WorkflowRuntime* current = nullptr;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("nested", std::string{});
            EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
            return Success("capacity-rejected");
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [&current](BoundExecution invocation, ExecutionDone done) {
                current->CalculateAsync(
                    std::move(invocation.request), Budget(),
                    [done = std::move(done)](ExecutorOutcome result) mutable {
                        if (result.IsSucceeded()) {
                            done(Success(std::move(result).TakeResultData()));
                        } else {
                            done(
                                {std::get<dcp::execution_contract::ExecutionFailure>(result.value),
                                 std::move(result.message)}
                            );
                        }
                    }
                );
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    current = &runtime;
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, StopUnwindsParentWhileNonCooperativeComputeKeepsActivity)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::mutex mutex;
    std::condition_variable condition;
    bool release = false;
    auto entered = std::make_shared<std::promise<void>>();
    auto computing = entered->get_future();
    auto unwound = std::make_shared<std::atomic<bool>>(false);
    dcp::plugin::ComputeRuntimeOptions options;
    options.activity = gate;
    options.executionTimeout = 0ms;
    dcp::plugin::ComputeRuntime compute(
        std::make_unique<Compute>([&mutex, &condition, &release, entered] {
            entered->set_value();
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [&release] { return release; });
            return Success("late");
        }),
        options
    );
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([unwound](const ExecutionRequest&, const WorkflowContext& context) {
            struct Scope
            {
                std::shared_ptr<std::atomic<bool>> unwound;
                ~Scope() { unwound->store(true); }
            } taskId{unwound};
            auto result = context.ForPlugin(std::string("test.workflow")).Call("compute", std::string{});
            ADD_FAILURE() << "根停止后不得恢复普通业务代码";
            return result;
        }),
        gate,
        WithChildCalls(
            [&compute](BoundExecution invocation, ExecutionDone done) {
                compute.CalculateAsync(
                    std::move(invocation.request), Budget(),
                    [done = std::move(done)](ExecutorOutcome result) mutable {
                        if (result.IsSucceeded()) {
                            done(Success(std::move(result).TakeResultData()));
                        } else {
                            done(
                                {std::get<dcp::execution_contract::ExecutionFailure>(result.value),
                                 std::move(result.message)}
                            );
                        }
                    }
                );
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    const auto computingStatus = computing.wait_for(2s);
    runtime.RequestStop();
    const auto parentStatus = result.wait_for(500ms);
    const bool cleaned = unwound->load();
    const auto active = gate->Active();
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        condition.notify_all();
    }
    compute.Stop();
    EXPECT_EQ(computingStatus, std::future_status::ready);
    ASSERT_EQ(parentStatus, std::future_status::ready);
    const auto stopped = result.get();
    EXPECT_EQ(stopped.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(stopped.ExecutionMayContinue());
    EXPECT_TRUE(cleaned);
    EXPECT_EQ(active, 1U);
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(gate->Active(), 0U);
}

TEST(WorkflowRuntimeTest, DeadlineCancelsWaitAndLateCallbackOnlyOwnsCompletionCell)
{
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto invoked = callback->get_future();
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("slow", std::string{});
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [callback, cancelled](BoundExecution invocation, ExecutionDone done) {
                EXPECT_LE(invocation.remainingTimeout, 50U);
                callback->set_value(std::move(done));
                return [cancelled] { cancelled->store(true); };
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 50ms;
    auto result = Submit(runtime, "root", budget);
    ASSERT_EQ(invoked.wait_for(2s), std::future_status::ready);
    auto late = invoked.get();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto timedOut = result.get();
    EXPECT_EQ(timedOut.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timedOut.ExecutionMayContinue());
    EXPECT_TRUE(cancelled->load());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    late(Success("late"));
    EXPECT_EQ(runtime.Snapshot().liveSessions, 0U);
}

TEST(WorkflowRuntimeTest, RawCallPreparesAndChecksBusinessResultWithActivity)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([gate](const ExecutionRequest&, const WorkflowContext& context) {
            EXPECT_EQ(gate->Active(), 1U);
            const auto parameters = std::to_string(7);
            auto result = context.ForPlugin(std::string("test.integer")).Call("typed", parameters);
            EXPECT_EQ(gate->Active(), 1U);
            EXPECT_TRUE(result.IsSucceeded());
            if (!result.IsSucceeded()) {
                return result;
            }
            EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, "encoded-result");
            return Success("checked");
        }),
        gate,
        WithChildCalls(
            [](BoundExecution invocation, ExecutionDone done) {
                EXPECT_EQ(invocation.request.inputData, "7");
                done(Success("encoded-result"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, RawCallPreservesChildFailureAndSkipsBusinessDecode)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    bool decoded = false;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
            const auto result = context.ForPlugin(std::string("test.integer")).Call("double", std::to_string(7));
            if (result.IsSucceeded()) {
                decoded = true;
                std::stoi(std::get<ExecutionSuccess>(result.value).resultData);
            }
            const auto* failure = std::get_if<dcp::execution_contract::ExecutionFailure>(&result.value);
            EXPECT_NE(failure, nullptr);
            if (failure) {
                EXPECT_EQ(failure->code, ExecutionCode::kTimeout);
                EXPECT_EQ(result.message, "子执行尚未退出");
                EXPECT_EQ(failure->diagnostics, "保留原始诊断");
                EXPECT_EQ(failure->externalCode, 17);
                EXPECT_TRUE(result.ExecutionMayContinue());
            }
            return Success("已处理子失败");
        }),
        gate,
        WithChildCalls(
            [](BoundExecution, ExecutionDone done) {
                done(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子执行尚未退出", "保留原始诊断", 17, true));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    EXPECT_TRUE(Submit(runtime, "typed-failure").get().IsSucceeded());
    EXPECT_FALSE(decoded);
}

TEST(WorkflowRuntimeTest, CompletionTailRetainsActivityAndLogicalSession)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto entered = std::make_shared<std::promise<void>>();
    auto callbackStarted = entered->get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    auto bodies = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([bodies](const ExecutionRequest&, const WorkflowContext&) {
            ++*bodies;
            return Success("done");
        }),
        gate,
        WithChildCalls(
            [](BoundExecution, ExecutionDone done) {
                done(Success("unused"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    runtime.CalculateAsync(Request("first"), Budget(), [entered, released](ExecutorOutcome) {
        entered->set_value();
        released.wait();
    });
    const auto started = callbackStarted.wait_for(2s);
    auto second = Submit(runtime, "second");
    const auto beforeRelease = second.wait_for(30ms);
    const auto sessions = runtime.Snapshot().liveSessions;
    const auto active = gate->Active();
    const auto executions = bodies->load();
    release.set_value();
    EXPECT_EQ(started, std::future_status::ready);
    EXPECT_EQ(beforeRelease, std::future_status::timeout);
    EXPECT_EQ(sessions, 2U);
    EXPECT_EQ(active, 1U);
    EXPECT_EQ(executions, 1);
    ASSERT_EQ(second.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(second.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, RejectsOversizedChildResultAndBatchInput)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxCallInputSize = 3;
    auto files = std::make_shared<WorkflowFiles>();
    options.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    options.invokeTask = [files](
                             dcp::execution_contract::ChildCallMetadata metadata, dcp::payload::Payload,
                             std::chrono::steady_clock::time_point, dcp::TaskPayloadReceiverFactory receive,
                             dcp::TaskDone done
                         ) {
        EXPECT_EQ(metadata.call.maxResultSize, 2U);
        dcp::payload::Payload result(std::string("123"));
        auto begun = receive(dcp::PayloadEncoding::kJson, result.ByteSize(), result.Digest());
        const auto* failure = std::get_if<dcp::storage::FileFailure>(&begun);
        EXPECT_NE(failure, nullptr);
        EXPECT_EQ(files->store->Snapshot().usedSize, 0U);
        done(dcp::TaskOutcome::Failed(
            ExecutionCode::kExecutionFailed, failure ? failure->message : "测试结果超出请求预算"
        ));
        return dcp::plugin::WorkflowCancellation{};
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            const auto caller = context.ForPlugin(std::string("test.workflow"));
            EXPECT_EQ(caller.Call("large-result", std::string{}, 2).Code(), ExecutionCode::kExecutionFailed);
            EXPECT_THROW(caller.Call("large-input", std::string("1234")), std::invalid_argument);
            EXPECT_THROW(caller.Call("empty", std::vector<std::string>{}, CallOptions{0}), std::invalid_argument);
            EXPECT_THROW(caller.Call("empty", std::string{}, 0), std::invalid_argument);
            return Success("ok");
        }),
        std::make_shared<RuntimeActivity>(1), options
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, BoundsAllRetainedBatchResultsTogether)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxBatchResultSize = 3;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto results = context.ForPlugin(std::string("test.workflow"))
                               .Call("child", std::vector<std::string>(2), CallOptions{2});
            EXPECT_EQ(std::get<ExecutionSuccess>(results[0].value).resultData, "12");
            EXPECT_EQ(results[1].Code(), ExecutionCode::kUnavailable);
            return Success("bounded");
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [](BoundExecution, ExecutionDone done) {
                done(Success("12"));
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, RootAndChildInputsShareOneRetainedInputBudget)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxRetainedInputSize = 6;
    auto invoked = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("child", std::string("12345"));
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [invoked](BoundExecution, ExecutionDone done) {
                ++*invoked;
                done(Success("unexpected"));
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.inputData = "rr";
    runtime.CalculateAsync(std::move(request), Budget(), [promise](ExecutorOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(invoked->load(), 0);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
}

TEST(WorkflowRuntimeTest, WaitingParentAndNewRootCannotEachSpendTheSameInputQuota)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxRetainedInputSize = 6;
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto invoked = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest& request, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call(request.operation, std::string("cc"));
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [callback, invoked](BoundExecution invocation, ExecutionDone done) {
                ++*invoked;
                if (invocation.request.operation == "first") {
                    callback->set_value(std::move(done));
                } else {
                    done(Success("unexpected"));
                }
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    auto start = [&runtime](std::string operation) {
        auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
        auto result = promise->get_future();
        auto request = Request(std::move(operation));
        request.inputData = "rr";
        runtime.CalculateAsync(std::move(request), Budget(), [promise](ExecutorOutcome outcome) {
            promise->set_value(std::move(outcome));
        });
        return result;
    };
    auto first = start("first");
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto complete = pending.get();
    auto second = start("second");
    const auto secondStatus = second.wait_for(2s);
    complete(Success("first-done"));
    complete = {};
    ASSERT_EQ(secondStatus, std::future_status::ready);
    EXPECT_EQ(second.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(invoked->load(), 1);
    ASSERT_EQ(first.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(first.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
}

TEST(WorkflowRuntimeTest, ChildInputReservationSurvivesParentTimeoutUntilCallbackCaptureIsReleased)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxRetainedInputSize = 3;
    options.shutdownTimeout = 30ms;
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("slow", std::string("cc"));
        }),
        std::make_shared<RuntimeActivity>(1),
        WithChildCalls(
            [callback](BoundExecution, ExecutionDone done) {
                callback->set_value(std::move(done));
                return dcp::plugin::WorkflowCancellation{};
            },
            options
        )
    );
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.inputData = "r";
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 100ms;
    runtime.CalculateAsync(std::move(request), budget, [promise](ExecutorOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    EXPECT_EQ(runtime.Snapshot().inputSize, 3U);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    runtime.RequestStop();
    EXPECT_FALSE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputSize, 2U);
    late(Success("late"));
    EXPECT_EQ(runtime.Snapshot().inputSize, 2U);
    late = {};
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
}

TEST(WorkflowRuntimeTest, StopQueryFailureWhileWaitingUnwindsInsteadOfContinuingWithoutActivity)
{
    auto queried = std::make_shared<std::atomic<bool>>(false);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto gate = std::make_shared<RuntimeActivity>(1);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            try {
                auto result = context.ForPlugin(std::string("test.workflow")).Call("slow", std::string{});
                ADD_FAILURE() << "停止查询故障后不能恢复普通业务代码";
                return result;
            } catch (const std::exception&) {
                ADD_FAILURE() << "等待期间不能把停止查询异常交给业务继续运行";
                return Success("unsafe");
            }
        }),
        gate,
        WithChildCalls(
            [queried, callback](BoundExecution, ExecutionDone done) {
                callback->set_value(std::move(done));
                queried->store(true);
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto budget = Budget();
    budget.stopRequested = [queried]() -> bool {
        if (queried->load()) {
            throw std::runtime_error("停止查询故障");
        }
        return false;
    };
    auto result = Submit(runtime, "root", budget);
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kExecutionFailed);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().waiting, 0U);
    EXPECT_EQ(runtime.Snapshot().resumeQueued, 0U);
    EXPECT_EQ(gate->Active(), 0U);
    late(Success("late"));
}

TEST(WorkflowRuntimeTest, StopWhileQueuedForActivityCancelsOutstandingChildrenAndReportsContinuation)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto cancelled = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto outcomes = context.ForPlugin(std::string("test.workflow"))
                                .Call("child", std::vector<std::string>{"first", "second"}, CallOptions{2});
            return std::move(outcomes.front());
        }),
        gate,
        WithChildCalls(
            [gate, callback, cancelled](BoundExecution invocation, ExecutionDone done) {
                if (invocation.request.inputData == "first") {
                    done(Success("first-done"));
                    return dcp::plugin::WorkflowCancellation{};
                }
                EXPECT_TRUE(gate->Enter({}));
                callback->set_value(std::move(done));
                return dcp::plugin::WorkflowCancellation{[cancelled] { ++*cancelled; }};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (runtime.Snapshot().resumeQueued == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    const auto queued = runtime.Snapshot().resumeQueued;
    runtime.RequestStop();
    const auto stopped = result.wait_for(500ms);
    const auto requested = cancelled->load();
    const auto stillActive = gate->Active();
    gate->Leave();
    late(Success("late"));
    late = {};
    EXPECT_EQ(queued, 1U);
    ASSERT_EQ(stopped, std::future_status::ready);
    auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(requested, 1);
    EXPECT_EQ(stillActive, 1U);
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().resumeQueued, 0U);
}

TEST(WorkflowRuntimeTest, ComputeAndWaitingWorkflowShareSessionsAndRetainedInputs)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    auto admission = std::make_shared<dcp::plugin::RuntimeAdmission>(1, 8);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    dcp::plugin::WorkflowRuntimeOptions workflowOptions;
    workflowOptions.admission = admission;
    WorkflowRuntime workflow(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("compute", std::string("abc"));
        }),
        activity,
        WithChildCalls(
            [callback](BoundExecution, ExecutionDone done) {
                callback->set_value(std::move(done));
                return dcp::plugin::WorkflowCancellation{};
            },
            workflowOptions
        )
    );
    dcp::plugin::ComputeRuntimeOptions computeOptions;
    computeOptions.admission = admission;
    computeOptions.activity = activity;
    computeOptions.executionTimeout = 0ms;
    dcp::plugin::ComputeRuntime compute(std::make_unique<Compute>([] { return Success("leaf"); }), computeOptions);
    auto finished = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = finished->get_future();
    auto request = Request("root");
    request.inputData = "root";
    workflow.CalculateAsync(std::move(request), Budget(), [finished](ExecutorOutcome outcome) {
        finished->set_value(std::move(outcome));
    });
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    EXPECT_EQ(admission->Snapshot().sessions, 1U);
    EXPECT_EQ(admission->Snapshot().inputSize, 7U);
    // 等待祖先仍占逻辑会话，虽然 activity 已归还；零字节 Compute 也不能绕过实例会话上限。
    std::optional<ExecutorOutcome> rejected;
    compute.CalculateAsync(Request("compute"), Budget(), [&](ExecutorOutcome outcome) {
        rejected = std::move(outcome);
    });
    EXPECT_TRUE(rejected);
    if (rejected) {
        EXPECT_EQ(rejected->Code(), ExecutionCode::kUnavailable);
    }
    late(Success("child"));
    late = {};
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    workflow.RequestStop();
    EXPECT_TRUE(workflow.WaitStopped());
    compute.RequestStop();
    EXPECT_TRUE(compute.WaitStopped());
    EXPECT_EQ(admission->Snapshot().sessions, 0U);
    EXPECT_EQ(admission->Snapshot().inputSize, 0U);
}

TEST(WorkflowRuntimeTest, RawCollectionPreservesIndicesWithInlineOutOfOrderCompletion)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    std::vector<std::pair<std::string, ExecutionDone>> pending;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([activity](const ExecutionRequest&, const WorkflowContext& context) {
            EXPECT_EQ(activity->Active(), 1U);
            const auto values = context.ForPlugin(std::string("test.integer"))
                                    .Call("double", std::vector<std::string>{"2", "1", "3"}, {3});
            EXPECT_EQ(activity->Active(), 1U);
            EXPECT_EQ(std::stoi(std::get<ExecutionSuccess>(values[0].value).resultData), 4);
            EXPECT_EQ(std::stoi(std::get<ExecutionSuccess>(values[1].value).resultData), 2);
            EXPECT_EQ(std::stoi(std::get<ExecutionSuccess>(values[2].value).resultData), 6);
            return Success("ordered");
        }),
        activity,
        WithChildCalls(
            [&](BoundExecution invocation, ExecutionDone done) {
                EXPECT_EQ(activity->Active(), 0U);
                pending.emplace_back(invocation.request.inputData, std::move(done));
                if (pending.size() == 3) {
                    for (const auto index : {2U, 0U, 1U}) {
                        pending[index].second(Success(std::to_string(std::stoi(pending[index].first) * 2)));
                        pending[index].second = {};
                    }
                }
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(WorkflowRuntimeTest, BusinessDecodeFailureStopsFollowingLazyDispatch)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    std::atomic<int> dispatched{0};
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([activity](const ExecutionRequest&, const WorkflowContext& context) {
            const auto summary =
                context.ForPlugin(std::string("test.integer"))
                    .Call(
                        "checked", 3,
                        [](std::size_t index) -> dcp::plugin::CallResult<std::string> {
                            return std::to_string(index + 1);
                        },
                        [activity](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                            EXPECT_EQ(activity->Active(), 1U);
                            return dcp::plugin::CallFailure{ExecutionCode::kExecutionFailed, "输出业务校验失败", {}};
                        },
                        {1, CallFailurePolicy::kStopPending}
                    );
            EXPECT_EQ(std::get<dcp::plugin::CallFailure>(summary[0]).code, ExecutionCode::kExecutionFailed);
            EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[1]));
            EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[2]));
            return Success("checked");
        }),
        activity,
        WithChildCalls(
            [&dispatched](BoundExecution, ExecutionDone done) {
                ++dispatched;
                done(Success("invalid"));
                return dcp::plugin::WorkflowCancellation{};
            },
            dcp::plugin::WorkflowRuntimeOptions{}
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(dispatched.load(), 1);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(WorkflowRuntimeTest, SharedAdmissionCoversBudgetCaptureDestruction)
{
    struct Cleanup
    {
        std::promise<void> entered;
        std::shared_future<void> release;
        ~Cleanup()
        {
            entered.set_value();
            release.wait();
        }
    };
    auto cleanup = std::make_shared<Cleanup>();
    auto entered = cleanup->entered.get_future();
    std::promise<void> release;
    cleanup->release = release.get_future().share();
    auto admission = std::make_shared<dcp::plugin::RuntimeAdmission>(1, 8);
    dcp::plugin::ComputeRuntimeOptions options;
    options.admission = admission;
    options.executionTimeout = 0ms;
    options.shutdownTimeout = 20ms;
    dcp::plugin::ComputeRuntime runtime(std::make_unique<Compute>([] { return Success("done"); }), options);
    auto budget = Budget();
    budget.stopRequested = [cleanup] { return false; };
    cleanup.reset();
    auto request = Request("compute");
    request.inputData = "held";
    std::promise<ExecutorOutcome> complete;
    auto result = complete.get_future();
    runtime.CalculateAsync(std::move(request), std::move(budget), [&complete](ExecutorOutcome value) {
        complete.set_value(std::move(value));
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(admission->Snapshot().sessions, 1U);
    EXPECT_EQ(admission->Snapshot().inputSize, 4U);
    runtime.RequestStop();
    EXPECT_FALSE(runtime.WaitStopped());
    release.set_value();
    const auto drainedBy = std::chrono::steady_clock::now() + 1s;
    bool drained = false;
    do {
        drained = runtime.WaitStopped();
        if (!drained) {
            std::this_thread::sleep_for(1ms);
        }
    } while (!drained && std::chrono::steady_clock::now() < drainedBy);
    EXPECT_TRUE(drained);
    EXPECT_EQ(admission->Snapshot().sessions, 0U);
    EXPECT_EQ(admission->Snapshot().inputSize, 0U);
}

TEST(WorkflowRuntimeTest, NativeFileResultWaitsForParentActivityBeforeBusinessConsumption)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-workflow-file-" + dcp::GenerateUuidV4());
    struct Cleanup
    {
        std::filesystem::path directory;
        ~Cleanup() { std::filesystem::remove_all(directory); }
    } cleanup{directory};
    dcp::storage::FileStoreOptions fileOptions;
    fileOptions.directory = directory;
    fileOptions.maxTotalSize = 4 * dcp::payload::kChunkBytes;
    fileOptions.maxFileSize = 2 * dcp::payload::kChunkBytes;
    fileOptions.minFreeSize = 0;
    auto files = std::make_shared<dcp::storage::FileStore>(fileOptions);
    auto activity = std::make_shared<RuntimeActivity>(1);
    constexpr auto encoding = dcp::PayloadEncoding::kJson;
    const std::string bytes(dcp::payload::kChunkBytes + 77, 'x');
    std::promise<void> received;
    auto delivered = received.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    struct ReleaseOnExit
    {
        std::promise<void>& release;
        bool completed = false;
        void Complete()
        {
            if (!completed) {
                completed = true;
                release.set_value();
            }
        }
        ~ReleaseOnExit() { Complete(); }
    };
    dcp::plugin::WorkflowRuntimeOptions options;
    options.files = files;
    options.invokeTask = [activity, &bytes, &received, released](
                             dcp::execution_contract::ChildCallMetadata metadata, dcp::payload::Payload input,
                             std::chrono::steady_clock::time_point, dcp::TaskPayloadReceiverFactory receive,
                             dcp::TaskDone done
                         ) {
        EXPECT_EQ(activity->Active(), 0U);
        EXPECT_EQ(metadata.call.inputSize, input.ByteSize());
        dcp::payload::Payload candidate(bytes);
        auto started = receive(encoding, bytes.size(), candidate.Digest());
        auto& receiver = std::get<dcp::payload::PayloadReceiver>(started);
        EXPECT_FALSE(receiver.Write(std::string_view(bytes).substr(0, dcp::payload::kChunkBytes)));
        EXPECT_FALSE(receiver.Write(std::string_view(bytes).substr(dcp::payload::kChunkBytes)));
        auto result = receiver.Finish();
        auto resultPayload = std::get<dcp::payload::Payload>(std::move(result));
        EXPECT_FALSE(resultPayload.IsMemory());
        EXPECT_TRUE(activity->Enter([] { return false; }));
        done(dcp::TaskOutcome::Succeeded(
            encoding, std::move(resultPayload), "子任务已交付",
            {{"test.workflow", "1.0", std::string(64, 'a')},
             metadata.call.selection.operation,
             "11111111-1111-4111-8111-111111111111"}
        ));
        received.set_value();
        released.wait();
        activity->Leave();
        return dcp::plugin::WorkflowCancellation{};
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([activity, &bytes](const ExecutionRequest&, const WorkflowContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("solve", std::string{});
            EXPECT_TRUE(result.IsSucceeded()) << result.message;
            EXPECT_EQ(activity->Active(), 1U);
            EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, bytes);
            return Success("父业务已消费");
        }),
        activity, options
    );
    // 测试线程独占放行责任；提前退出先放行，再让 Runtime 析构排空。
    ReleaseOnExit releaseOnExit{release};
    auto result = Submit(runtime, "root");
    ASSERT_EQ(delivered.wait_for(2s), std::future_status::ready);
    EXPECT_GE(files->Snapshot().usedSize, bytes.size());
    EXPECT_EQ(result.wait_for(10ms), std::future_status::timeout);
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(files->Snapshot().usedSize, 0U);
}

TEST(WorkflowRuntimeTest, NativeResultCapacityIsRejectedBeforeReceiverAllocation)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-workflow-capacity-" + dcp::GenerateUuidV4());
    struct Cleanup
    {
        std::filesystem::path directory;
        ~Cleanup() { std::filesystem::remove_all(directory); }
    } cleanup{directory};
    dcp::storage::FileStoreOptions fileOptions;
    fileOptions.directory = directory;
    fileOptions.minFreeSize = 0;
    auto files = std::make_shared<dcp::storage::FileStore>(fileOptions);
    dcp::plugin::WorkflowRuntimeOptions options;
    options.files = files;
    options.maxBatchResultSize = 3;
    options.invokeTask = [](dcp::execution_contract::ChildCallMetadata, dcp::payload::Payload,
                            std::chrono::steady_clock::time_point, dcp::TaskPayloadReceiverFactory receive,
                            dcp::TaskDone done) {
        const auto encoding = dcp::PayloadEncoding::kJson;
        dcp::payload::Payload result(std::string("1234"));
        auto started = receive(encoding, 4, result.Digest());
        EXPECT_TRUE(std::holds_alternative<dcp::storage::FileFailure>(started));
        done(dcp::TaskOutcome::Failed(ExecutionCode::kTransportFailure, "接收端拒绝后关闭"));
        return dcp::plugin::WorkflowCancellation{};
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("solve", std::string{});
            EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
            return Success("容量拒绝已处理");
        }),
        std::make_shared<RuntimeActivity>(1), options
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(files->Snapshot().usedSize, 0U);
    EXPECT_EQ(files->Snapshot().entries, 0U);
}

}  // namespace
