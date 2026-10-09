#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/ComputeRuntime.h"
#include "plugins/framework/execution/ExecutionTracker.h"
#include "plugins/framework/execution/WorkflowRuntime.h"

namespace {
using namespace std::chrono_literals;
using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionDone;
using dcp::execution_contract::ExecutionInvocation;
using dcp::execution_contract::ExecutionOutcome;
using dcp::execution_contract::ExecutionRequest;
using dcp::plugin::CallFailurePolicy;
using dcp::plugin::CallOptions;
using dcp::plugin::PluginExecutionBudget;
using dcp::plugin::RuntimeActivity;
using dcp::plugin::WorkflowContext;
using dcp::plugin::WorkflowRuntime;

class Workflow final : public dcp::plugin::PluginWorkflowExecutor
{
public:
    using Handler = std::function<ExecutionOutcome(const ExecutionRequest&, const WorkflowContext&)>;
    explicit Workflow(Handler handler)
        : m_handler(std::move(handler))
    {
    }
    ExecutionOutcome ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext& context) override
    {
        return m_handler(request, context);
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
    ExecutionOutcome Execute(const ExecutionRequest&, const dcp::plugin::PluginExecutionContext&) override
    {
        return m_handler();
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

ExecutionInvocation Child(std::string operation)
{
    ExecutionInvocation invocation;
    invocation.request = Request(std::move(operation));
    invocation.remainingTimeoutMs = 2000;
    return invocation;
}

PluginExecutionBudget Budget()
{
    PluginExecutionBudget budget;
    budget.deadline = std::chrono::steady_clock::now() + 2s;
    return budget;
}

std::future<ExecutionOutcome> Submit(
    WorkflowRuntime& runtime, std::string operation, PluginExecutionBudget budget = Budget()
)
{
    auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = promise->get_future();
    runtime.CalculateAsync(Request(std::move(operation)), std::move(budget), [promise](ExecutionOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    return result;
}

dcp::plugin::OperationRef<int, int> IntegerOperation()
{
    dcp::plugin::OperationRef<int, int> operation;
    operation.target = {"test.integer", "1.0.0", std::string(64, 'a')};
    operation.operation = "double";
    operation.encode = [](int value) -> dcp::plugin::CallResult<dcp::execution_contract::ExecutionPayload> {
        return dcp::execution_contract::ExecutionPayload{
            "test.integer", 1, dcp::execution_contract::PayloadEncoding::kJson, std::to_string(value)
        };
    };
    operation.decode = [](dcp::execution_contract::ExecutionPayload payload) -> dcp::plugin::CallResult<int> {
        return std::stoi(payload.InlineData());
    };
    return operation;
}

TEST(WorkflowRuntimeTest, InlineFailureKeepsPreparedUnsentItemNotDispatched)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    const auto operation = IntegerOperation();
    std::size_t issued = 0;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const auto summary = context.Call(
            operation, std::vector<int>{1, 2}, [](int value) -> dcp::plugin::CallResult<int> { return value; },
            [](std::size_t, dcp::plugin::CallResult<dcp::plugin::CompletedCall<int>>)
                -> std::optional<dcp::plugin::CallFailure> { return std::nullopt; },
            CallOptions{2, CallFailurePolicy::kStopPending}
        );
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary.items[0]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary.items[1]));
        return ExecutionOutcome::Succeeded("完成");
    });
    WorkflowRuntime runtime(
        std::move(handler),
        [&](ExecutionInvocation, ExecutionDone done) {
            ++issued;
            done(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "首项失败"));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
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
    const auto operation = IntegerOperation();
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const std::vector<int> workItems{1, 2, 3, 4, 5, 6};
        const auto summary = context.Call(
            operation, workItems,
            [&](int value) -> dcp::plugin::CallResult<int> {
                EXPECT_EQ(gate->Active(), 1U);
                prepared.push_back(value);
                return value;
            },
            [&](std::size_t index, dcp::plugin::CallResult<dcp::plugin::CompletedCall<int>> result
            ) -> std::optional<dcp::plugin::CallFailure> {
                EXPECT_EQ(gate->Active(), 1U);
                consumed.push_back(index);
                if (index == 1) {
                    return dcp::plugin::CallFailure{ExecutionCode::kExecutionFailed, "物理校验失败", {}};
                }
                EXPECT_TRUE(std::holds_alternative<dcp::plugin::CompletedCall<int>>(result));
                return std::nullopt;
            },
            CallOptions{2, CallFailurePolicy::kStopPending}
        );
        EXPECT_EQ(prepared, (std::vector<int>{1, 2}));
        EXPECT_EQ(consumed, (std::vector<std::size_t>{0, 1}));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary.items[1]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary.items[2]));
        return ExecutionOutcome::Succeeded("完成");
    });
    WorkflowRuntime runtime(
        std::move(handler),
        [&](ExecutionInvocation invocation, ExecutionDone done) {
            EXPECT_EQ(gate->Active(), 0U);
            ++issued;
            const int value = std::stoi(invocation.request.input.InlineData());
            done(ExecutionOutcome::Succeeded(
                {"test.integer", 1, dcp::execution_contract::PayloadEncoding::kJson, std::to_string(value * 2)}, {},
                dcp::execution_contract::ExecutionReceipt{operation.target, "double", "actual-instance"}
            ));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
    );
    EXPECT_TRUE(Submit(runtime, "lazy").get().IsSucceeded());
    EXPECT_EQ(issued, 2U);
}

TEST(WorkflowRuntimeTest, LazyPreparationReservesBytesBeforeNextItemAndRollsBackFirstFailure)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto admission = std::make_shared<dcp::plugin::RuntimeAdmission>(16, 8);
    auto operation = IntegerOperation();
    operation.encode = [](int) -> dcp::plugin::CallResult<dcp::execution_contract::ExecutionPayload> {
        return dcp::execution_contract::ExecutionPayload{
            "test.integer", 1, dcp::execution_contract::PayloadEncoding::kJson, "123"
        };
    };
    std::size_t prepared = 0;
    std::size_t dispatched = 0;
    dcp::plugin::WorkflowRuntimeOptions options;
    options.admission = admission;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        const auto summary = context.Call(
            operation, std::vector<int>{0, 1, 2, 3},
            [&](int value) -> dcp::plugin::CallResult<int> {
                EXPECT_EQ(admission->Snapshot().inputBytes, prepared * 3);
                ++prepared;
                return value;
            },
            [](std::size_t, dcp::plugin::CallResult<dcp::plugin::CompletedCall<int>>)
                -> std::optional<dcp::plugin::CallFailure> { return std::nullopt; }
        );
        EXPECT_EQ(prepared, 3U);
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary.items[0]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary.items[2]));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary.items[3]));
        EXPECT_EQ(admission->Snapshot().inputBytes, 0U);
        return ExecutionOutcome::Succeeded("rollback");
    });
    WorkflowRuntime runtime(
        std::move(handler),
        [&](ExecutionInvocation, ExecutionDone) {
            ++dispatched;
            return dcp::plugin::WorkflowCancellation{};
        },
        gate, options
    );
    auto result = Submit(runtime, "lazy");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(dispatched, 0U);
}

TEST(WorkflowRuntimeTest, LazyCollectAllPreservesOutOfOrderReceiptsWithoutAccumulatingResultBytes)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    const auto operation = IntegerOperation();
    std::vector<std::pair<int, ExecutionDone>> pending;
    std::size_t issued = 0;
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxBatchResultBytes = 2;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
        std::vector<int> values(6, 0);
        const auto summary = context.Call(
            operation, std::vector<int>{1, 2, 3, 4, 5, 6},
            [](int value) -> dcp::plugin::CallResult<int> {
                if (value == 3) {
                    return dcp::plugin::CallFailure{ExecutionCode::kInvalidArgument, "准备拒绝", {}};
                }
                return value;
            },
            [&](std::size_t index, dcp::plugin::CallResult<dcp::plugin::CompletedCall<int>> result
            ) -> std::optional<dcp::plugin::CallFailure> {
                EXPECT_EQ(gate->Active(), 1U);
                const auto& completed = std::get<dcp::plugin::CompletedCall<int>>(result);
                EXPECT_EQ(completed.receipt.pluginInstanceId, "actual-" + std::to_string(index + 1));
                values[index] = completed.value;
                return std::nullopt;
            },
            {2, CallFailurePolicy::kCollectAll}
        );
        EXPECT_EQ(values, (std::vector<int>{1, 2, 0, 4, 5, 6}));
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(summary.items[2]));
        EXPECT_TRUE(std::holds_alternative<dcp::execution_contract::ExecutionReceipt>(summary.items[5]));
        return ExecutionOutcome::Succeeded("ordered");
    });
    WorkflowRuntime runtime(
        std::move(handler),
        [&](ExecutionInvocation invocation, ExecutionDone done) {
            EXPECT_EQ(gate->Active(), 0U);
            const auto value = std::stoi(invocation.request.input.InlineData());
            ++issued;
            pending.emplace_back(value, std::move(done));
            if (pending.size() == 2 || value == 4) {
                while (!pending.empty()) {
                    auto item = std::move(pending.back());
                    pending.pop_back();
                    item.second(ExecutionOutcome::Succeeded(
                        {"test.integer", 1, dcp::execution_contract::PayloadEncoding::kJson, std::to_string(item.first)
                        },
                        {},
                        dcp::execution_contract::ExecutionReceipt{
                            operation.target, "double", "actual-" + std::to_string(item.first)
                        }
                    ));
                }
            }
            return dcp::plugin::WorkflowCancellation{};
        },
        gate, options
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
        const auto operation = IntegerOperation();
        const std::vector<int> stackItems{1, 2};
        context.Call(
            operation, stackItems, [](int value) -> dcp::plugin::CallResult<int> { return value; },
            [&](std::size_t,
                dcp::plugin::CallResult<dcp::plugin::CompletedCall<int>>) -> std::optional<dcp::plugin::CallFailure> {
                ++consumed;
                return std::nullopt;
            },
            {1, CallFailurePolicy::kStopPending}
        );
        return ExecutionOutcome::Succeeded("unexpected");
    });
    WorkflowRuntime runtime(
        std::move(handler),
        [callback, &cancelled](ExecutionInvocation, ExecutionDone done) {
            callback->set_value(std::move(done));
            return dcp::plugin::WorkflowCancellation{[&cancelled] { ++cancelled; }};
        },
        gate
    );
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 50ms;
    auto result = Submit(runtime, "lazy", budget);
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(cancelled.load(), 1);
    late(ExecutionOutcome::Succeeded("late"));
    late = {};
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(consumed.load(), 0);
}

TEST(WorkflowRuntimeTest, ResultTransportCompletesBeforeActivityResumeAndRetainsZeroByteScopeTail)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    auto tracker = std::make_shared<dcp::plugin::ExecutionTracker>();
    dcp::execution_contract::TaskScope scope;
    scope.rootTaskId = dcp::GenerateUuidV4();
    scope.taskId = scope.rootTaskId;
    scope.scopeId = dcp::GenerateUuidV4();
    scope.kind = dcp::PluginOperationKind::kWorkflow;
    std::promise<void> entered;
    auto transportEntered = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<ExecutionDone> submitted;
    auto callback = submitted.get_future();
    dcp::plugin::WorkflowRuntimeOptions options;
    options.materializeResult = [activity, &entered, released](
                                    ExecutionOutcome result, const dcp::execution_contract::TaskScope&,
                                    std::chrono::steady_clock::time_point
                                ) {
        EXPECT_EQ(activity->Active(), 0U);
        entered.set_value();
        released.wait();
        return result;
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            return context.Call(Child("compute"));
        }),
        [&submitted](ExecutionInvocation, ExecutionDone done) {
            submitted.set_value(std::move(done));
            return dcp::plugin::WorkflowCancellation{};
        },
        activity, options
    );
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 100ms;
    budget.executionLease = tracker->Admit(scope);
    auto request = Request("root");
    request.scope = scope;
    std::promise<ExecutionOutcome> complete;
    auto finished = complete.get_future();
    runtime.CalculateAsync(std::move(request), std::move(budget), [&complete](ExecutionOutcome result) {
        complete.set_value(std::move(result));
    });
    ASSERT_EQ(callback.wait_for(2s), std::future_status::ready);
    auto receiver =
        std::async(std::launch::async, [done = callback.get()] { done(ExecutionOutcome::Succeeded("data")); });
    ASSERT_EQ(transportEntered.wait_for(2s), std::future_status::ready);
    ASSERT_EQ(finished.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(finished.get().Code(), ExecutionCode::kTimeout);
    const auto before = tracker->Find(scope);
    ASSERT_TRUE(before);
    if (!before) {
        release.set_value();
        receiver.get();
        return;
    }
    EXPECT_EQ(before->phase, dcp::execution_contract::ExecutionPhase::kReturned);
    release.set_value();
    receiver.get();
    const auto after = tracker->Find(scope);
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
            return ExecutionOutcome::Succeeded("leaf");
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
        auto result = context.Call(Child(child));
        EXPECT_EQ(gate->Active(), 1U);
        return result;
    });
    WorkflowRuntime runtime(
        std::move(handler),
        [&compute, &current](ExecutionInvocation invocation, ExecutionDone done) {
            auto budget = Budget();
            budget.deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs);
            if (invocation.request.operation == "compute") {
                compute.CalculateAsync(std::move(invocation.request), budget, std::move(done));
            } else {
                current->CalculateAsync(std::move(invocation.request), budget, std::move(done));
            }
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
    );
    current = &runtime;
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(result.get().ResultData(), "leaf");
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
    dcp::execution_contract::TaskScope scope;
    scope.rootTaskId = "root-task";
    scope.taskId = scope.rootTaskId;
    scope.scopeId = "current-scope";
    scope.kind = dcp::PluginOperationKind::kWorkflow;
    auto seen = std::make_shared<std::promise<std::string>>();
    auto actualCaller = seen->get_future();
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto invocation = Child("child");
            invocation.callerScope = dcp::execution_contract::TaskScope{};
            invocation.callerScope->scopeId = "forged-scope";
            invocation.request.scope = invocation.callerScope;
            return context.Call(std::move(invocation));
        }),
        [seen](ExecutionInvocation invocation, ExecutionDone done) {
            EXPECT_FALSE(invocation.request.scope);
            if (invocation.callerScope) {
                seen->set_value(invocation.callerScope->scopeId);
            } else {
                seen->set_value("missing");
            }
            done(ExecutionOutcome::Succeeded("bound"));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1)
    );
    auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.scope = scope;
    runtime.CalculateAsync(std::move(request), Budget(), [promise](ExecutionOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    ASSERT_EQ(actualCaller.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(actualCaller.get(), "current-scope");
    scope.kind = dcp::PluginOperationKind::kCompute;
    request = Request("compute-scope");
    request.scope = scope;
    auto rejected = std::make_shared<std::promise<ExecutionOutcome>>();
    auto rejection = rejected->get_future();
    runtime.CalculateAsync(std::move(request), Budget(), [rejected](ExecutionOutcome outcome) {
        rejected->set_value(std::move(outcome));
    });
    ASSERT_EQ(rejection.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(rejection.get().Code(), ExecutionCode::kInvalidArgument);
}

TEST(WorkflowRuntimeTest, InlineCompletionAndChildFailureAreOrdinaryResults)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto result = context.Call(Child("missing"));
            EXPECT_EQ(result.Code(), ExecutionCode::kNotFound);
            context.ReportProgress({"处理子错误", 1, 1});
            return ExecutionOutcome::Succeeded("handled");
        }),
        [](ExecutionInvocation, ExecutionDone done) {
            done(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "子操作不存在"));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(result.get().ResultData(), "handled");
}

TEST(WorkflowRuntimeTest, CollectionCallUsesSingleInvokeAndPreservesInputOrder)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto completions = std::make_shared<std::vector<ExecutionDone>>();
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            std::vector<ExecutionInvocation> children;
            for (std::size_t index = 0; index < 3; ++index) {
                children.push_back(Child("child"));
            }
            auto results = context.Call(std::move(children), CallOptions{3, CallFailurePolicy::kCollectAll});
            EXPECT_EQ(results.size(), 3U);
            EXPECT_EQ(results[0].ResultData(), "0");
            EXPECT_EQ(results[1].ResultData(), "1");
            EXPECT_EQ(results[2].ResultData(), "2");
            return ExecutionOutcome::Succeeded("ordered");
        }),
        [completions, gate](ExecutionInvocation, ExecutionDone done) {
            EXPECT_EQ(gate->Active(), 0U);
            completions->push_back(std::move(done));
            if (completions->size() == 3) {
                for (std::size_t index = 3; index > 0; --index) {
                    (*completions)[index - 1](ExecutionOutcome::Succeeded(std::to_string(index - 1)));
                }
            }
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(result.get().ResultData(), "ordered");
}

TEST(WorkflowRuntimeTest, StopPendingDoesNotSubmitAfterInlineFailure)
{
    auto calls = std::make_shared<std::atomic<std::size_t>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            std::vector<ExecutionInvocation> children(5, Child("child"));
            auto results = context.Call(std::move(children), CallOptions{4, CallFailurePolicy::kStopPending});
            EXPECT_EQ(results.size(), 5U);
            EXPECT_EQ(results[0].Code(), ExecutionCode::kExecutionFailed);
            EXPECT_EQ(results[1].Code(), ExecutionCode::kNotDispatched);
            return ExecutionOutcome::Succeeded("stopped");
        }),
        [calls](ExecutionInvocation, ExecutionDone done) {
            ++*calls;
            done(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "物理结果非法"));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1)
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
            auto result = context.Call(Child("nested"));
            EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
            return ExecutionOutcome::Succeeded("capacity-rejected");
        }),
        [&current](ExecutionInvocation invocation, ExecutionDone done) {
            current->CalculateAsync(std::move(invocation.request), Budget(), std::move(done));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1), options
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
            return ExecutionOutcome::Succeeded("late");
        }),
        options
    );
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([unwound](const ExecutionRequest&, const WorkflowContext& context) {
            struct Scope
            {
                std::shared_ptr<std::atomic<bool>> unwound;
                ~Scope() { unwound->store(true); }
            } scope{unwound};
            auto result = context.Call(Child("compute"));
            ADD_FAILURE() << "根停止后不得恢复普通业务代码";
            return result;
        }),
        [&compute](ExecutionInvocation invocation, ExecutionDone done) {
            compute.CalculateAsync(std::move(invocation.request), Budget(), std::move(done));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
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
            return context.Call(Child("slow"));
        }),
        [callback, cancelled](ExecutionInvocation invocation, ExecutionDone done) {
            EXPECT_LE(invocation.remainingTimeoutMs, 50U);
            callback->set_value(std::move(done));
            return [cancelled] { cancelled->store(true); };
        },
        std::make_shared<RuntimeActivity>(1)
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
    late(ExecutionOutcome::Succeeded("late"));
    EXPECT_EQ(runtime.Snapshot().liveSessions, 0U);
}

TEST(WorkflowRuntimeTest, TypedCallRunsCodecsWithActivityAndReturnsDecodeFailure)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    dcp::plugin::OperationRef<int, std::string> operation;
    operation.operation = "typed";
    operation.encode = [gate](int input) -> dcp::plugin::CallResult<dcp::execution_contract::ExecutionPayload> {
        EXPECT_EQ(gate->Active(), 1U);
        return dcp::execution_contract::ExecutionPayload{
            "typed.input", 1, dcp::execution_contract::PayloadEncoding::kJson, std::to_string(input)
        };
    };
    operation.decode = [gate](dcp::execution_contract::ExecutionPayload) -> dcp::plugin::CallResult<std::string> {
        EXPECT_EQ(gate->Active(), 1U);
        return dcp::plugin::CallFailure{ExecutionCode::kExecutionFailed, "业务结果校验失败", {}};
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([operation](const ExecutionRequest&, const WorkflowContext& context) {
            auto result = context.Call(operation, 7);
            EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(result));
            return ExecutionOutcome::Succeeded("checked");
        }),
        [](ExecutionInvocation invocation, ExecutionDone done) {
            EXPECT_EQ(invocation.request.input.InlineData(), "7");
            done(ExecutionOutcome::Succeeded("encoded-result"));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, TypedCallPreservesChildFailureAndSkipsDecode)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto operation = IntegerOperation();
    bool decoded = false;
    operation.decode = [&](dcp::execution_contract::ExecutionPayload) -> dcp::plugin::CallResult<int> {
        decoded = true;
        return 0;
    };
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([&](const ExecutionRequest&, const WorkflowContext& context) {
            const auto result = context.Call(operation, 7);
            const auto* failure = std::get_if<dcp::plugin::CallFailure>(&result);
            EXPECT_NE(failure, nullptr);
            if (failure) {
                EXPECT_EQ(failure->code, ExecutionCode::kTimeout);
                EXPECT_EQ(failure->message, "子执行尚未退出");
                EXPECT_EQ(failure->diagnostics, "保留原始诊断");
                EXPECT_EQ(failure->externalCode, 17);
                EXPECT_TRUE(failure->executionMayContinue);
            }
            return ExecutionOutcome::Succeeded("已处理子失败");
        }),
        [](ExecutionInvocation, ExecutionDone done) {
            done(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子执行尚未退出", "保留原始诊断", 17, true));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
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
            return ExecutionOutcome::Succeeded("done");
        }),
        [](ExecutionInvocation, ExecutionDone done) {
            done(ExecutionOutcome::Succeeded("unused"));
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
    );
    runtime.CalculateAsync(Request("first"), Budget(), [entered, released](ExecutionOutcome) {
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
    options.maxCallInputBytes = 3;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto invocation = Child("large-result");
            invocation.maxResultBytes = 2;
            EXPECT_EQ(context.Call(std::move(invocation)).Code(), ExecutionCode::kExecutionFailed);
            invocation = Child("large-input");
            invocation.request.input.InlineData() = "1234";
            EXPECT_THROW(context.Call(std::move(invocation)), std::invalid_argument);
            EXPECT_THROW(context.Call(std::vector<ExecutionInvocation>{}, CallOptions{0}), std::invalid_argument);
            return ExecutionOutcome::Succeeded("ok");
        }),
        [](ExecutionInvocation, ExecutionDone done) {
            done(ExecutionOutcome::Succeeded("123"));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1), options
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, BoundsAllRetainedBatchResultsTogether)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxBatchResultBytes = 3;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            std::vector<ExecutionInvocation> children(2, Child("child"));
            auto results = context.Call(std::move(children), CallOptions{2});
            EXPECT_EQ(results[0].ResultData(), "12");
            EXPECT_EQ(results[1].Code(), ExecutionCode::kUnavailable);
            return ExecutionOutcome::Succeeded("bounded");
        }),
        [](ExecutionInvocation, ExecutionDone done) {
            done(ExecutionOutcome::Succeeded("12"));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1), options
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(WorkflowRuntimeTest, RootAndChildInputsShareOneRetainedInputBudget)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxRetainedInputBytes = 6;
    auto invoked = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto child = Child("child");
            child.request.input.InlineData() = "12345";
            return context.Call(std::move(child));
        }),
        [invoked](ExecutionInvocation, ExecutionDone done) {
            ++*invoked;
            done(ExecutionOutcome::Succeeded("unexpected"));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1), options
    );
    auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.input.InlineData() = "rr";
    runtime.CalculateAsync(std::move(request), Budget(), [promise](ExecutionOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(invoked->load(), 0);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputBytes, 0U);
}

TEST(WorkflowRuntimeTest, WaitingParentAndNewRootCannotEachSpendTheSameInputQuota)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxRetainedInputBytes = 6;
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto invoked = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest& request, const WorkflowContext& context) {
            auto child = Child(request.operation);
            child.request.input.InlineData() = "cc";
            return context.Call(std::move(child));
        }),
        [callback, invoked](ExecutionInvocation invocation, ExecutionDone done) {
            ++*invoked;
            if (invocation.request.operation == "first") {
                callback->set_value(std::move(done));
            } else {
                done(ExecutionOutcome::Succeeded("unexpected"));
            }
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1), options
    );
    auto start = [&runtime](std::string operation) {
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto result = promise->get_future();
        auto request = Request(std::move(operation));
        request.input.InlineData() = "rr";
        runtime.CalculateAsync(std::move(request), Budget(), [promise](ExecutionOutcome outcome) {
            promise->set_value(std::move(outcome));
        });
        return result;
    };
    auto first = start("first");
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto complete = pending.get();
    auto second = start("second");
    const auto secondStatus = second.wait_for(2s);
    complete(ExecutionOutcome::Succeeded("first-done"));
    complete = {};
    ASSERT_EQ(secondStatus, std::future_status::ready);
    EXPECT_EQ(second.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(invoked->load(), 1);
    ASSERT_EQ(first.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(first.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputBytes, 0U);
}

TEST(WorkflowRuntimeTest, ChildInputReservationSurvivesParentTimeoutUntilCallbackCaptureIsReleased)
{
    dcp::plugin::WorkflowRuntimeOptions options;
    options.maxRetainedInputBytes = 3;
    options.shutdownTimeout = 30ms;
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            auto child = Child("slow");
            child.request.input.InlineData() = "cc";
            return context.Call(std::move(child));
        }),
        [callback](ExecutionInvocation, ExecutionDone done) {
            callback->set_value(std::move(done));
            return dcp::plugin::WorkflowCancellation{};
        },
        std::make_shared<RuntimeActivity>(1), options
    );
    auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.input.InlineData() = "r";
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 100ms;
    runtime.CalculateAsync(std::move(request), budget, [promise](ExecutionOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    EXPECT_EQ(runtime.Snapshot().inputBytes, 3U);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    runtime.RequestStop();
    EXPECT_FALSE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputBytes, 2U);
    late(ExecutionOutcome::Succeeded("late"));
    EXPECT_EQ(runtime.Snapshot().inputBytes, 2U);
    late = {};
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().inputBytes, 0U);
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
                auto result = context.Call(Child("slow"));
                ADD_FAILURE() << "停止查询故障后不能恢复普通业务代码";
                return result;
            } catch (const std::exception&) {
                ADD_FAILURE() << "等待期间不能把停止查询异常交给业务继续运行";
                return ExecutionOutcome::Succeeded("unsafe");
            }
        }),
        [queried, callback](ExecutionInvocation, ExecutionDone done) {
            callback->set_value(std::move(done));
            queried->store(true);
            return dcp::plugin::WorkflowCancellation{};
        },
        gate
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
    late(ExecutionOutcome::Succeeded("late"));
}

TEST(WorkflowRuntimeTest, StopWhileQueuedForActivityCancelsOutstandingChildrenAndReportsContinuation)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto cancelled = std::make_shared<std::atomic<int>>(0);
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const WorkflowContext& context) {
            std::vector<ExecutionInvocation> children{Child("first"), Child("second")};
            auto outcomes = context.Call(std::move(children), CallOptions{2});
            return std::move(outcomes.front());
        }),
        [gate, callback, cancelled](ExecutionInvocation invocation, ExecutionDone done) {
            if (invocation.request.operation == "first") {
                done(ExecutionOutcome::Succeeded("first-done"));
                return dcp::plugin::WorkflowCancellation{};
            }
            EXPECT_TRUE(gate->Enter({}));
            callback->set_value(std::move(done));
            return dcp::plugin::WorkflowCancellation{[cancelled] { ++*cancelled; }};
        },
        gate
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
    late(ExecutionOutcome::Succeeded("late"));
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
            auto invocation = Child("compute");
            invocation.request.input.InlineData() = "abc";
            return context.Call(std::move(invocation));
        }),
        [callback](ExecutionInvocation, ExecutionDone done) {
            callback->set_value(std::move(done));
            return dcp::plugin::WorkflowCancellation{};
        },
        activity, workflowOptions
    );
    dcp::plugin::ComputeRuntimeOptions computeOptions;
    computeOptions.admission = admission;
    computeOptions.activity = activity;
    computeOptions.executionTimeout = 0ms;
    dcp::plugin::ComputeRuntime compute(
        std::make_unique<Compute>([] { return ExecutionOutcome::Succeeded("leaf"); }), computeOptions
    );
    auto finished = std::make_shared<std::promise<ExecutionOutcome>>();
    auto result = finished->get_future();
    auto request = Request("root");
    request.input.InlineData() = "root";
    workflow.CalculateAsync(std::move(request), Budget(), [finished](ExecutionOutcome outcome) {
        finished->set_value(std::move(outcome));
    });
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    EXPECT_EQ(admission->Snapshot().sessions, 1U);
    EXPECT_EQ(admission->Snapshot().inputBytes, 7U);
    // 等待祖先仍占逻辑会话，虽然 activity 已归还；零字节 Compute 也不能绕过实例会话上限。
    std::optional<ExecutionOutcome> rejected;
    compute.CalculateAsync(Request("compute"), Budget(), [&](ExecutionOutcome outcome) {
        rejected = std::move(outcome);
    });
    EXPECT_TRUE(rejected);
    if (rejected) {
        EXPECT_EQ(rejected->Code(), ExecutionCode::kUnavailable);
    }
    late(ExecutionOutcome::Succeeded("child"));
    late = {};
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    workflow.RequestStop();
    EXPECT_TRUE(workflow.WaitStopped());
    compute.RequestStop();
    EXPECT_TRUE(compute.WaitStopped());
    EXPECT_EQ(admission->Snapshot().sessions, 0U);
    EXPECT_EQ(admission->Snapshot().inputBytes, 0U);
}

TEST(WorkflowRuntimeTest, TypedCollectionPreservesIndicesWithInlineOutOfOrderCompletion)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    dcp::plugin::OperationRef<int, int> operation;
    operation.operation = "double";
    operation.encode = [activity](int value) -> dcp::plugin::CallResult<dcp::execution_contract::ExecutionPayload> {
        EXPECT_EQ(activity->Active(), 1U);
        return dcp::execution_contract::ExecutionPayload{
            "test.input", 1, dcp::execution_contract::PayloadEncoding::kJson, std::to_string(value)
        };
    };
    operation.decode = [activity](dcp::execution_contract::ExecutionPayload value) -> dcp::plugin::CallResult<int> {
        EXPECT_EQ(activity->Active(), 1U);
        return std::stoi(value.InlineData());
    };
    std::vector<std::pair<std::string, ExecutionDone>> pending;
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([operation](const ExecutionRequest&, const WorkflowContext& context) {
            const auto values = context.Call(operation, std::vector<int>{2, 1, 3}, {3});
            EXPECT_EQ(std::get<int>(values[0]), 4);
            EXPECT_EQ(std::get<int>(values[1]), 2);
            EXPECT_EQ(std::get<int>(values[2]), 6);
            return ExecutionOutcome::Succeeded("ordered");
        }),
        [&](ExecutionInvocation invocation, ExecutionDone done) {
            EXPECT_EQ(activity->Active(), 0U);
            pending.emplace_back(invocation.request.input.InlineData(), std::move(done));
            if (pending.size() == 3) {
                for (const auto index : {2U, 0U, 1U}) {
                    pending[index].second(
                        ExecutionOutcome::Succeeded(std::to_string(std::stoi(pending[index].first) * 2))
                    );
                    pending[index].second = {};
                }
            }
            return dcp::plugin::WorkflowCancellation{};
        },
        activity
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(WorkflowRuntimeTest, TypedDecodeFailureStopsFollowingDispatch)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    dcp::plugin::OperationRef<int, int> operation;
    operation.operation = "checked";
    operation.encode = [](int value) -> dcp::plugin::CallResult<dcp::execution_contract::ExecutionPayload> {
        return dcp::execution_contract::ExecutionPayload{
            "test.input", 1, dcp::execution_contract::PayloadEncoding::kJson, std::to_string(value)
        };
    };
    operation.decode = [activity](dcp::execution_contract::ExecutionPayload) -> dcp::plugin::CallResult<int> {
        EXPECT_EQ(activity->Active(), 1U);
        return dcp::plugin::CallFailure{ExecutionCode::kExecutionFailed, "输出 schema 或业务校验失败", {}};
    };
    std::atomic<int> dispatched{0};
    WorkflowRuntime runtime(
        std::make_unique<Workflow>([operation](const ExecutionRequest&, const WorkflowContext& context) {
            const auto values =
                context.Call(operation, std::vector<int>{1, 2, 3}, {1, CallFailurePolicy::kStopPending});
            EXPECT_EQ(std::get<dcp::plugin::CallFailure>(values[0]).code, ExecutionCode::kExecutionFailed);
            EXPECT_EQ(std::get<dcp::plugin::CallFailure>(values[1]).code, ExecutionCode::kNotDispatched);
            EXPECT_EQ(std::get<dcp::plugin::CallFailure>(values[2]).code, ExecutionCode::kNotDispatched);
            return ExecutionOutcome::Succeeded("checked");
        }),
        [&dispatched](ExecutionInvocation, ExecutionDone done) {
            ++dispatched;
            done(ExecutionOutcome::Succeeded("invalid"));
            return dcp::plugin::WorkflowCancellation{};
        },
        activity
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
    dcp::plugin::ComputeRuntime runtime(
        std::make_unique<Compute>([] { return ExecutionOutcome::Succeeded("done"); }), options
    );
    auto budget = Budget();
    budget.stopRequested = [cleanup] { return false; };
    cleanup.reset();
    auto request = Request("compute");
    request.input.InlineData() = "held";
    std::promise<ExecutionOutcome> complete;
    auto result = complete.get_future();
    runtime.CalculateAsync(std::move(request), std::move(budget), [&complete](ExecutionOutcome value) {
        complete.set_value(std::move(value));
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(admission->Snapshot().sessions, 1U);
    EXPECT_EQ(admission->Snapshot().inputBytes, 4U);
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
    EXPECT_EQ(admission->Snapshot().inputBytes, 0U);
}

}  // namespace
