#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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

#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

#include "../AbiTestFixture.h"
#include "../PluginTestFixture.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/api/PluginContextPorts.h"
#include "plugins/framework/execution/ExecutionRuntime.h"
#include "plugins/framework/execution/ExecutionTracker.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "support/NativeTaskTestSupport.h"
#include "support/ScopeExit.h"
#include "transport/TaskExecution.h"

namespace {
using dcp::execution_contract::ExecutionSuccess;
using namespace std::chrono_literals;
using dcp::BoundExecution;
using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionDone;
using dcp::execution_contract::ExecutionOutcome;
using dcp::plugin::CallFailurePolicy;
using dcp::plugin::CallOptions;
using dcp::plugin::ExecutionRequest;
using dcp::plugin::ExecutorOutcome;
using dcp::plugin::PluginExecutionBudget;
using dcp::plugin::RuntimeActivity;
using dcp::plugin::WorkflowCall;

bool WaitUntil(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (!condition() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    return condition();
}
ExecutionOutcome Success(dcp::PayloadEncoding encoding, std::string bytes, std::string message = {})
{
    return ExecutionOutcome::Succeeded(
        encoding, std::move(bytes), std::move(message),
        {{"test.workflow", "1.0"}, "solve", "11111111-1111-4111-8111-111111111111"}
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

using dcp::plugin::ExecutionRuntime;
using dcp::plugin::ExecutionRuntimeState;
using dcp::plugin::PluginContextPorts;
using dcp::plugin::PluginExecutionContext;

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

/** @brief 独立机制测试显式建立实例准入；不是另一套机制内默认策略。 */
dcp::plugin::ExecutionRuntimeOptions WorkflowOptions()
{
    dcp::plugin::ExecutionRuntimeOptions options;
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 64 * 1024 * 1024);
    // 默认禁用算法看门狗，便于独立观察父调用期限。
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.executionTimeout = 0ms;
    });
    return options;
}

dcp::plugin::ExecutionRuntimeOptions WithActivity(
    dcp::plugin::ExecutionRuntimeOptions options, std::shared_ptr<RuntimeActivity> activity
)
{
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.author.maxActiveExecutions = activity->Capacity();
    });
    options.activity = std::move(activity);
    return options;
}

dcp::plugin::PluginExecutionTask PreparedTask(ExecutionRequest request)
{
    return {
        std::move(request.requestId),
        {{std::move(request.operation), dcp::PayloadEncoding::kProtobuf, dcp::PayloadEncoding::kProtobuf},
         16 * 1024 * 1024,
         256 * 1024 * 1024},
        dcp::payload::Payload(request.Input())
    };
}
dcp::plugin::PluginExecutionTask PreparedTask(dcp::execution_contract::ExecutionRequest request)
{
    return PreparedTask(
        ExecutionRequest{std::move(request.requestId), std::move(request.operation), std::move(request.inputData)}
    );
}

/** @brief 子调用桩继续使用业务字节，结果必须先通过正式接收工厂取得额度。 */
dcp::plugin::ExecutionRuntimeOptions WithChildCalls(
    std::function<dcp::plugin::WorkflowCancellation(BoundExecution, ExecutionDone)> invoke,
    dcp::plugin::ExecutionRuntimeOptions options = WorkflowOptions()
)
{
    if (!options.children.files) {
        auto files = std::make_shared<WorkflowFiles>();
        options.children.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    }
    options.children.invokeTask = [invoke = std::move(invoke
                                   )](dcp::TaskStreamChildRequest child, dcp::payload::Payload input,
                                      dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done) {
        dcp::execution_contract::ExecutionAssignment assignment{
            {{child.operation.pluginId, "1.0"}, child.operation.operation},
            {child.caller.taskId,
             {},
             child.controlInstanceId,
             child.caller.nodeInstanceId,
             child.caller.pluginInstanceId},
            child.request.requestId,
            dcp::PayloadEncoding::kJson
        };
        BoundExecution invocation{std::move(assignment), std::move(input), child.request.deadline};
        return invoke(std::move(invocation), dcp::test::TaskResultAdapter(std::move(done), std::move(receive)));
    };
    return options;
}

class Workflow final : public dcp::plugin::test_fixture::TestPlugin
{
public:
    using Handler = std::function<ExecutionOutcome(const ExecutionRequest&, const PluginExecutionContext&)>;
    explicit Workflow(Handler handler)
        : m_handler(std::move(handler))
    {
    }
    dcp::plugin::ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
        override
    {
        return Candidate(m_handler(request, context));
    }

private:
    Handler m_handler;
};

class Compute final : public dcp::plugin::test_fixture::TestPlugin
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

dcp::plugin::PluginExecutionTask Request(std::string operation)
{
    ExecutionRequest request;
    request.operation = std::move(operation);
    request.requestId = "root";
    return PreparedTask(std::move(request));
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
    ExecutionRuntime& runtime, std::string operation, PluginExecutionBudget budget = Budget(),
    std::size_t maxResultBytes = 256 * 1024 * 1024
)
{
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    auto request = Request(std::move(operation));
    request.operation.maxResultBytes = maxResultBytes;
    runtime.CalculateAsync(std::move(request), std::move(budget), [promise](ExecutorOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    return result;
}

const dcp::PluginRelease kIntegerRelease{"test.integer", "1.0.0"};

enum class ChildDispatchFault
{
    kStandardException,
    kUnknownException
};

/** @brief 独立子进程阻断随机源，保留已持有缓存目录 FD 的相对 I/O，不污染后续测试。 */
void RejectOperatingSystemEntropy()
{
    std::vector<sock_filter> filter{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getrandom, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
#ifdef SYS_open
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_open, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
#endif
#ifdef SYS_openat2
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat2, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
#endif
    };
    const std::array<sock_filter, 7> directoryRelativeIo{{
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat, 0, 5),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(AT_FDCWD), 0, 3),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args) + 2 * sizeof(std::uint64_t)),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, O_DIRECTORY, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    }};
    filter.insert(filter.end(), directoryRelativeIo.begin(), directoryRelativeIo.end());
    sock_fprog program{static_cast<unsigned short>(filter.size()), filter.data()};
    ASSERT_EQ(::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
}

void ExpectChildDispatchFailureCleanup(ChildDispatchFault fault)
{
    auto firstDone = std::make_shared<ExecutionDone>();
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    auto dispatched = std::make_shared<std::atomic<int>>(0);
    auto activity = std::make_shared<RuntimeActivity>(1);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            CallOptions options{2, CallFailurePolicy::kStopPending};
            const auto results =
                context.ForPlugin("test.integer").Call("double", std::vector<std::string>{"7", "8"}, options);
            EXPECT_EQ(results.size(), 2U);
            EXPECT_EQ(results.at(1).Code(), ExecutionCode::kInternal);
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "集合中有子调用派发失败");
        }),
        WithActivity(
            WithChildCalls([firstDone, cancelled, dispatched, fault](BoundExecution, ExecutionDone done) {
                if (++*dispatched == 2) {
                    if (fault == ChildDispatchFault::kStandardException) {
                        throw std::runtime_error("子调用派发标准异常");
                    }
                    throw 17;
                }
                *firstDone = std::move(done);
                return dcp::plugin::WorkflowCancellation([firstDone, cancelled] {
                    if (!cancelled->exchange(true)) {
                        auto failure = dcp::execution_contract::ExecutionFailure::Create(
                            ExecutionCode::kCancelled, dcp::execution_contract::ExecutionFact::kMayContinue
                        );
                        (*firstDone)({std::move(failure), "子调用已取消，真实尾部仍由完成捕获持有"});
                    }
                });
            }),
            activity
        )
    );
    dcp::test::ScopeExit releaseCapture([firstDone] { *firstDone = {}; });
    auto pending = Submit(runtime, "dispatch-failure");
    ASSERT_EQ(pending.wait_for(3s), std::future_status::ready);
    const auto result = pending.get();
    EXPECT_EQ(result.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(result.ExecutionMayContinue());
    EXPECT_TRUE(cancelled->load());
    EXPECT_EQ(runtime.Snapshot().waiting, 0U);
    // 派发失败项已销毁输入；只有第一项真实通信捕获继续持有一字节。
    EXPECT_EQ(runtime.Snapshot().inputSize, 1U);
    EXPECT_EQ(dispatched->load(), 2);
    ASSERT_TRUE(*firstDone);
    // 父集合已经结束，重复迟到回调只触及独立回复状态，仍保留真实捕获直到显式释放。
    (*firstDone)(Success("迟到结果"));
    (*firstDone)(Success("重复迟到结果"));
    EXPECT_EQ(runtime.Snapshot().waiting, 0U);
    releaseCapture.Run();
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().liveSessions, 0U);
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
    EXPECT_EQ(activity->Active(), 0U);
}

void ExpectDispatchWithoutOperatingSystemEntropy()
{
    auto firstDone = std::make_shared<ExecutionDone>();
    auto firstRequestId = std::make_shared<std::string>();
    auto dispatched = std::make_shared<std::atomic<int>>(0);
    auto activity = std::make_shared<RuntimeActivity>(1);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            const auto results =
                context.ForPlugin("test.integer")
                    .Call("double", std::vector<std::string>{"7", "8"}, CallOptions{2, CallFailurePolicy::kCollectAll});
            EXPECT_EQ(results.size(), 2U);
            EXPECT_TRUE(results.at(0).IsSucceeded());
            EXPECT_TRUE(results.at(1).IsSucceeded());
            return Success("正常完成");
        }),
        WithActivity(
            WithChildCalls([firstDone, firstRequestId, dispatched](BoundExecution invocation, ExecutionDone done) {
                EXPECT_TRUE(dcp::IsValidUuid(invocation.assignment.requestId));
                if (++*dispatched == 1) {
                    *firstRequestId = invocation.assignment.requestId;
                    *firstDone = std::move(done);
                    RejectOperatingSystemEntropy();
                } else {
                    EXPECT_NE(invocation.assignment.requestId, *firstRequestId);
                    done(Success("第二项"));
                    (*firstDone)(Success("第一项"));
                }
                return dcp::plugin::WorkflowCancellation{};
            }),
            activity
        )
    );
    dcp::test::ScopeExit releaseCapture([firstDone] { *firstDone = {}; });
    auto pending = Submit(runtime, "without-os-entropy");
    ASSERT_EQ(pending.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(pending.get().IsSucceeded());
    EXPECT_EQ(dispatched->load(), 2);
    EXPECT_EQ(runtime.Snapshot().waiting, 0U);
    releaseCapture.Run();
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().liveSessions, 0U);
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
    EXPECT_EQ(activity->Active(), 0U);
}

TEST(ChildCallsDeathTest, InitializedUuidSourceDispatchesWithoutOperatingSystemEntropy)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(
        {
            ExpectDispatchWithoutOperatingSystemEntropy();
            std::_Exit(::testing::Test::HasFailure() ? 1 : 0);
        },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST(ChildCallsTest, StandardDispatchExceptionStillClosesTheBatch)
{
    ExpectChildDispatchFailureCleanup(ChildDispatchFault::kStandardException);
}

TEST(ChildCallsTest, UnknownDispatchExceptionStillClosesTheBatch)
{
    ExpectChildDispatchFailureCleanup(ChildDispatchFault::kUnknownException);
}

TEST(PluginExecutionContextTest, PluginCallerPreservesRawBytesAndLeavesReleaseSelectionToPlatform)
{
    std::size_t calls = 0;
    PluginContextPorts ports{
        [&calls](std::vector<WorkflowCall> invocations, CallOptions options, PluginContextPorts::CallConsumer) {
            EXPECT_EQ(options.maxInFlight, 1U);
            EXPECT_EQ(invocations.size(), 1U);
            auto& invocation = invocations.front();
            EXPECT_EQ(invocation.target.pluginId, "test.raw");
            EXPECT_EQ(invocation.target.operation, "calculate");
            EXPECT_EQ(invocation.target.pluginId, "test.raw");
            EXPECT_EQ(invocation.inputData, std::string("a\0b", 3));
            ++calls;
            std::vector<ExecutionOutcome> outcomes;
            outcomes.push_back(Success("result"));
            return outcomes;
        },
        [] { return false; },
        {},
        {}
    };
    auto context = ports.Bind();
    const auto caller = context.ForPlugin(std::string("test.raw"));
    EXPECT_TRUE(caller.Call("calculate", std::string("a\0b", 3)).IsSucceeded());
    EXPECT_EQ(calls, 1U);
}

TEST(PluginExecutionContextTest, InvalidCallOptionsDoNotReachEitherHostPort)
{
    std::size_t calls = 0;
    PluginContextPorts ports{
        [&](auto, auto, auto) {
            ++calls;
            return std::vector<ExecutionOutcome>{};
        },
        [] { return true; },
        {},
        [&](auto, auto, auto, auto) {
            ++calls;
            return std::vector<dcp::plugin::CallItemSummary>{};
        }
    };
    auto context = ports.Bind();
    // scoped enum 的固定 int 底层允许此转换；仅构造未知策略，验证作者入口仍拒绝非法值。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto invalidPolicy = static_cast<CallFailurePolicy>(-1);
    for (const auto options : {CallOptions{0, CallFailurePolicy::kCollectAll}, CallOptions{1, invalidPolicy}}) {
        const auto caller = context.ForPlugin("test.workflow");
        EXPECT_THROW(caller.Call("child", std::vector<std::string>{"input"}, options), std::invalid_argument);
        EXPECT_THROW(
            caller.Call(
                "child", 1, [](std::size_t) -> dcp::plugin::CallResult<std::string> { return std::string{}; },
                [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> { return std::nullopt; },
                options
            ),
            std::invalid_argument
        );
    }
    EXPECT_EQ(calls, 0U);
}

TEST(PluginExecutionContextTest, InvalidProgressThrowsWithoutObserverOrBeforeStopCheck)
{
    std::size_t stopChecks = 0;
    PluginContextPorts ports{
        [](auto, auto, auto) { return std::vector<ExecutionOutcome>{}; },
        [&] {
            ++stopChecks;
            return true;
        },
        {}
    };
    auto context = ports.Bind();
    EXPECT_NO_THROW(context.ReportProgress({"valid", 2, 0}));
    EXPECT_THROW(context.ReportProgress({"", 0, 0}), std::invalid_argument);
    EXPECT_THROW(context.ReportProgress({std::string(129, 's'), 0, 0}), std::invalid_argument);
    EXPECT_THROW(context.ReportProgress({"invalid", 2, 1}), std::invalid_argument);
    EXPECT_EQ(stopChecks, 0U);
}

TEST(PluginExecutionContextTest, AcceptedProgressGetsMonotonicRevisionAndCannotChangeTerminalTask)
{
    auto tracker = std::make_shared<dcp::plugin::ExecutionTracker>();
    auto lease = tracker->Admit("progress-task");
    ASSERT_TRUE(lease);
    PluginContextPorts ports{
        [](auto, auto, auto) { return std::vector<ExecutionOutcome>{}; }, [] { return false; },
        [lease](dcp::plugin::WorkflowProgress progress) {
            lease->Progress({std::move(progress.stage), progress.completed, progress.total});
        }
    };
    auto context = ports.Bind();
    context.ReportProgress({"preparing", 1, 3});
    auto state = tracker->Find("progress-task");
    ASSERT_TRUE(state && state->progress);
    if (!state || !state->progress) {
        return;
    }
    EXPECT_EQ(state->progress->revision, 1U);
    context.ReportProgress({"calculating", 2, 3});
    state = tracker->Find("progress-task");
    ASSERT_TRUE(state && state->progress);
    if (!state || !state->progress) {
        return;
    }
    EXPECT_EQ(state->progress->revision, 2U);
    EXPECT_EQ(lease->Complete(ExecutionCode::kSucceeded), ExecutionCode::kSucceeded);
    context.ReportProgress({"late", 3, 3});
    state = tracker->Find("progress-task");
    ASSERT_TRUE(state && state->progress);
    if (!state || !state->progress) {
        return;
    }
    EXPECT_EQ(state->progress->stage, "calculating");
    EXPECT_EQ(state->progress->revision, 2U);
    lease->Returned();
}

TEST(ChildCallsTest, StandaloneProgressIsObservedWithoutExecutionLease)
{
    std::vector<dcp::plugin::WorkflowProgress> observed;
    auto options = WorkflowOptions();
    options.children.progress = [&](const std::string& requestId, dcp::plugin::WorkflowProgress progress) {
        EXPECT_EQ(requestId, "root");
        observed.push_back(std::move(progress));
    };
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            context.ReportProgress({"working", 2, 0});
            return Success("");
        }),
        WithActivity(
            WithChildCalls(
                [](const BoundExecution&, const ExecutionDone&) { return dcp::plugin::WorkflowCancellation{}; }, options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto budget = Budget();
    EXPECT_FALSE(budget.executionLease);
    EXPECT_TRUE(Submit(runtime, "standalone", budget).get().IsSucceeded());
    ASSERT_EQ(observed.size(), 1U);
    EXPECT_EQ(observed.front().stage, "working");
    EXPECT_EQ(observed.front().completed, 2U);
    EXPECT_EQ(observed.front().total, 0U);
}

TEST(ChildCallsTest, StartupPortsAreSharedBySessionsWithoutCopyingTheirFrozenConfiguration)
{
    struct ProgressPort
    {
        ProgressPort(std::shared_ptr<std::atomic<bool>> frozen, std::shared_ptr<std::atomic<int>> calls)
            : frozen(std::move(frozen))
            , calls(std::move(calls))
        {
        }
        ProgressPort(const ProgressPort& other)
            : frozen(other.frozen)
            , calls(other.calls)
        {
            if (frozen->load()) {
                throw std::runtime_error("启动后不应为新执行会话复制固定端口");
            }
        }
        void operator()(const std::string& requestId, dcp::plugin::WorkflowProgress progress) const
        {
            EXPECT_EQ(requestId, "root");
            EXPECT_EQ(progress.stage, "working");
            ++*calls;
        }
        std::shared_ptr<std::atomic<bool>> frozen;
        std::shared_ptr<std::atomic<int>> calls;
    };
    auto frozen = std::make_shared<std::atomic<bool>>(false);
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto options = WorkflowOptions();
    options.children.progress = ProgressPort(frozen, calls);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            context.ReportProgress({"working", 1, 1});
            return Success("done");
        }),
        options
    );
    frozen->store(true);

    EXPECT_TRUE(Submit(runtime, "first").get().IsSucceeded());
    EXPECT_TRUE(Submit(runtime, "second").get().IsSucceeded());

    runtime.Stop();
    EXPECT_EQ(calls->load(), 2);
}

TEST(ChildCallsTest, InvalidProgressPrecedesCancellationAndValidProgressDoesNotReachObserver)
{
    auto tracker = std::make_shared<dcp::plugin::ExecutionTracker>();
    auto lease = tracker->Admit("cancelled-progress");
    ASSERT_TRUE(lease);
    std::atomic<bool> stopped{false};
    std::size_t observed = 0;
    bool invalidRejected = false;
    auto options = WorkflowOptions();
    options.children.progress = [&](const std::string&, const dcp::plugin::WorkflowProgress&) { ++observed; };
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
            EXPECT_TRUE(tracker->Cancel("cancelled-progress", ExecutionCode::kCancelled));
            stopped = true;
            try {
                context.ReportProgress({"", 0, 0});
            } catch (const std::invalid_argument&) {
                invalidRejected = true;
            }
            context.ReportProgress({"valid", 1, 1});
            return Success("unreachable");
        }),
        WithActivity(
            WithChildCalls(
                [](const BoundExecution&, const ExecutionDone&) { return dcp::plugin::WorkflowCancellation{}; }, options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto budget = Budget();
    budget.executionLease = lease;
    budget.stopRequested = [&] { return stopped.load(); };
    const auto result = Submit(runtime, "progress", budget).get();
    EXPECT_TRUE(invalidRejected);
    EXPECT_EQ(result.Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(observed, 0U);
    const auto state = tracker->Find("cancelled-progress");
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_FALSE(state->progress);
}

TEST(ChildCallsTest, StandaloneResultPolicyAndAdvertisedOperationLimitsAgree)
{
    auto options = WorkflowOptions();
    ExecutionRuntime runtime(
        std::make_unique<Workflow>(
            [](const ExecutionRequest& request, const PluginExecutionContext&) -> ExecutionOutcome {
                if (request.operation == "exact") {
                    return Success(std::string(5, 'x'));
                }
                if (request.operation == "oversized") {
                    return Success(std::string(6, 'x'));
                }
                if (request.operation == "malformed") {
                    return {dcp::execution_contract::ExecutionFailure{ExecutionCode::kSucceeded, {}, {}}, "非法失败码"};
                }
                if (request.operation == "diagnostic-bound") {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kExecutionFailed, std::string(4097, 'm'), std::string(64 * 1024, 'd')
                    );
                }
                return ExecutionOutcome::Failed(
                    ExecutionCode::kExecutionFailed, "诊断超限", std::string(64 * 1024 + 1, 'd')
                );
            }
        ),
        WithActivity(
            WithChildCalls(
                [](const BoundExecution&, const ExecutionDone&) { return dcp::plugin::WorkflowCancellation{}; }, options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    const auto exact = Submit(runtime, "exact", Budget(), 5).get();
    ASSERT_TRUE(exact.IsSucceeded());
    EXPECT_EQ(Bytes(exact).size(), 5U);
    EXPECT_EQ(Submit(runtime, "oversized", Budget(), 5).get().Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(Submit(runtime, "malformed", Budget(), 128 * 1024).get().Code(), ExecutionCode::kInternal);
    const auto bounded = Submit(runtime, "diagnostic-bound", Budget(), 128 * 1024).get();
    EXPECT_EQ(bounded.message.size(), 4096U);
    EXPECT_EQ(std::get<dcp::execution_contract::ExecutionFailure>(bounded.value).diagnostics.size(), 64U * 1024U);
    const auto oversized = Submit(runtime, "diagnostic-oversized", Budget(), 128 * 1024).get();
    EXPECT_TRUE(std::get<dcp::execution_contract::ExecutionFailure>(oversized.value).diagnostics.empty());
}

TEST(PluginExecutionContextTest, LazyConsumerExceptionBecomesFailureAndDoesNotRetainResultBody)
{
    PluginContextPorts ports{
        [](std::vector<WorkflowCall>, CallOptions, PluginContextPorts::CallConsumer) {
            return std::vector<ExecutionOutcome>{};
        },
        [] { return false; },
        {},
        [](std::size_t count, PluginContextPorts::InputPreparer prepare, CallOptions,
           PluginContextPorts::CallConsumer consume) {
            EXPECT_EQ(count, 2U);
            auto prepared = prepare(0);
            EXPECT_TRUE(std::holds_alternative<WorkflowCall>(prepared));
            EXPECT_EQ(std::get<WorkflowCall>(prepared).inputData, "parameters");
            auto outcome = Success("owned-result");
            auto consumed = consume(0, outcome);
            EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(consumed));
            dcp::plugin::CallSummary summaries(count, dcp::plugin::CallNotDispatched{});
            summaries[0] = std::move(consumed);
            return summaries;
        }
    };
    auto context = ports.Bind();
    const auto summary =
        context.ForPlugin(std::string("test.raw"))
            .Call(
                "calculate", 2,
                [](std::size_t) -> dcp::plugin::CallResult<std::string> { return std::string("parameters"); },
                [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                    throw std::runtime_error("业务消费失败");
                },
                CallOptions{2, CallFailurePolicy::kStopPending}
            );
    ASSERT_EQ(summary.size(), 2U);
    const auto& failure = std::get<dcp::plugin::CallFailure>(summary[0]);
    EXPECT_EQ(failure.code, ExecutionCode::kExecutionFailed);
    EXPECT_NE(failure.message.find("业务消费失败"), std::string::npos);
    EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[1]));
}

TEST(PluginExecutionContextTest, LazyConsumerFailuresPreserveTheChildContinuationBeforeMovingItsOutcome)
{
    enum class Consumption
    {
        kFailure,
        kContinuingFailure,
        kException
    };
    for (const bool childMayContinue : {false, true}) {
        for (const auto consumption :
             {Consumption::kFailure, Consumption::kContinuingFailure, Consumption::kException}) {
            SCOPED_TRACE(childMayContinue);
            SCOPED_TRACE(static_cast<int>(consumption));
            PluginContextPorts ports{
                [](auto, auto, auto) { return std::vector<ExecutionOutcome>{}; },
                [] { return false; },
                {},
                [childMayContinue](
                    std::size_t count, PluginContextPorts::InputPreparer prepare, CallOptions,
                    PluginContextPorts::CallConsumer consume
                ) {
                    EXPECT_EQ(count, 1U);
                    EXPECT_TRUE(std::holds_alternative<WorkflowCall>(prepare(0)));
                    auto outcome = ExecutionOutcome::Failed(
                        ExecutionCode::kTimeout, "子调用超时", "子调用诊断", 11, childMayContinue
                    );
                    auto consumed = consume(0, outcome);
                    EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallFailure>(consumed));
                    return dcp::plugin::CallSummary{std::move(consumed)};
                }
            };
            auto context = ports.Bind();
            const auto summary =
                context.ForPlugin("test.raw")
                    .Call(
                        "calculate", 1,
                        [](std::size_t) -> dcp::plugin::CallResult<std::string> { return std::string("parameters"); },
                        [childMayContinue, consumption](
                            std::size_t, ExecutionOutcome&& outcome
                        ) -> std::optional<dcp::plugin::CallFailure> {
                            const auto consumed = std::move(outcome);
                            EXPECT_EQ(consumed.ExecutionMayContinue(), childMayContinue);
                            // 消费者可以移动并重用原槽位，摘要必须保留消费前的子执行事实。
                            outcome = Success("replacement");
                            if (consumption == Consumption::kException) {
                                throw std::runtime_error("消费抛出");
                            }
                            return dcp::plugin::CallFailure{
                                ExecutionCode::kInvalidArgument, "消费拒绝", std::string("A\0Z", 3), 37,
                                consumption == Consumption::kContinuingFailure
                            };
                        }
                    );
            ASSERT_EQ(summary.size(), 1U);
            const auto* failure = std::get_if<dcp::plugin::CallFailure>(&summary.front());
            ASSERT_NE(failure, nullptr);
            EXPECT_EQ(
                failure->executionMayContinue, childMayContinue || consumption == Consumption::kContinuingFailure
            );
            if (consumption == Consumption::kException) {
                EXPECT_EQ(failure->code, ExecutionCode::kExecutionFailed);
                EXPECT_EQ(failure->message, "结果消费异常：消费抛出");
                EXPECT_TRUE(failure->diagnostics.empty());
                EXPECT_FALSE(failure->externalCode.has_value());
            } else {
                EXPECT_EQ(failure->code, ExecutionCode::kInvalidArgument);
                EXPECT_EQ(failure->message, "消费拒绝");
                EXPECT_EQ(failure->diagnostics, std::string("A\0Z", 3));
                EXPECT_EQ(failure->externalCode, 37);
            }
        }
    }
}

struct PreparedDeadlineObservation
{
    std::vector<std::chrono::steady_clock::time_point> deadlines;
    std::vector<std::uint64_t> remaining;
    std::vector<dcp::plugin::CallItemSummary> items;
};

PreparedDeadlineObservation ObservePreparedDeadlines(
    dcp::plugin::PluginCaller::InputPreparer prepare, PluginExecutionBudget budget = Budget(),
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
    auto options = WorkflowOptions();
    options.children.files = std::make_shared<dcp::storage::FileStore>(fileOptions);
    PreparedDeadlineObservation observation;
    options.children.invokeTask = [&observation](
                                      dcp::TaskStreamChildRequest metadata, dcp::payload::Payload,
                                      dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done
                                  ) {
        observation.deadlines.push_back(metadata.request.deadline);
        observation.remaining.push_back(
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           metadata.request.deadline - std::chrono::steady_clock::now()
            )
                                           .count())
        );
        done(dcp::test::DeliverTaskResult(Success("子结果"), receive));
        return dcp::plugin::WorkflowCancellation{};
    };
    auto handler = std::make_unique<Workflow>([&observation, prepare = std::move(prepare), failurePolicy](
                                                  const ExecutionRequest&, const PluginExecutionContext& context
                                              ) mutable {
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
    ExecutionRuntime runtime(std::move(handler), WithActivity(options, std::make_shared<RuntimeActivity>(1)));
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

TEST(ChildCallsTest, AbiWorkflowPreservesWindowAndBorrowedChildResults)
{
    std::size_t dispatched = 0;
    std::size_t consumed = 0;
    auto options = WithChildCalls([&](BoundExecution, ExecutionDone done) {
        ++dispatched;
        EXPECT_LE(dispatched - consumed, 2U);
        done(Success("42"));
        return dcp::plugin::WorkflowCancellation{};
    });
    auto plugin = dcp::plugin::test_fixture::MakeAbiPlugin(
        dcp::test::TestDescriptor(),
        [&](const dcp_plugin_call& call, dcp_plugin_buffer& output) {
            if (!call.workflow) {
                return static_cast<int32_t>(DCP_PLUGIN_INTERNAL);
            }
            const dcp_plugin_children children{
                dcp::plugin::Borrow("test.workflow"),
                dcp::plugin::Borrow("solve"),
                5,
                2,
                DCP_PLUGIN_COLLECT_ALL,
                &consumed,
                [](void*, uint64_t, dcp_plugin_bytes* input) {
                    *input = dcp::plugin::Borrow("7");
                    return static_cast<int32_t>(DCP_PLUGIN_OK);
                },
                [](void* state, uint64_t, const dcp_plugin_child_result* result) {
                    EXPECT_EQ(result->code, DCP_PLUGIN_CHILD_SUCCEEDED);
                    EXPECT_EQ(dcp::plugin::View(result->output), "42");
                    EXPECT_EQ(dcp::plugin::View(result->plugin_id), "test.workflow");
                    ++*static_cast<std::size_t*>(state);
                    return static_cast<int32_t>(DCP_PLUGIN_OK);
                }
            };
            const auto status = call.workflow->invoke(call.user, &children);
            if (status != DCP_PLUGIN_OK) {
                return status;
            }
            return dcp::plugin::test_fixture::ReturnBytes(output, "done");
        }
    );
    ExecutionRuntime runtime(std::move(plugin), std::move(options));
    auto pending = Submit(runtime, "workflow");
    ASSERT_EQ(pending.wait_for(1s), std::future_status::ready);
    const auto result = pending.get();
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(Bytes(result), "done");
    EXPECT_EQ(dispatched, 5U);
    EXPECT_EQ(consumed, 5U);
}

TEST(ChildCallsTest, LazyPreparationInheritsOneParentDeadlineWithoutDefaultTimeout)
{
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 130s;
    const auto parentDeadline = budget.deadline;
    const auto result = ObservePreparedDeadlines(
        [](std::size_t index) -> dcp::plugin::CallResult<std::string> {
            if (index == 1) {
                std::this_thread::sleep_for(20ms);
            }
            return std::to_string(index);
        },
        budget
    );
    ASSERT_EQ(result.deadlines.size(), 2U);
    for (const auto deadline : result.deadlines) {
        EXPECT_EQ(deadline, parentDeadline);
    }
    EXPECT_GT(result.remaining.front(), 120000U);
    EXPECT_LE(result.remaining.back(), result.remaining.front());
}

TEST(ChildCallsTest, InlineFailureKeepsPreparedUnsentItemNotDispatched)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::size_t issued = 0;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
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
    ExecutionRuntime runtime(
        std::move(handler), WithActivity(
                                WithChildCalls(
                                    [&](BoundExecution, ExecutionDone done) {
                                        ++issued;
                                        done(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "首项失败"));
                                        return dcp::plugin::WorkflowCancellation{};
                                    },
                                    WorkflowOptions()
                                ),
                                gate
                            )
    );
    EXPECT_TRUE(Submit(runtime, "inline-failure").get().IsSucceeded());
    EXPECT_EQ(issued, 1U);
}

TEST(ChildCallsTest, LazyCountIsRejectedByRuntimeBeforePreparingOrAllocatingTheResultCollection)
{
    std::size_t prepared = 0;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
        EXPECT_THROW(
            context.ForPlugin("test.integer")
                .Call(
                    "double", std::numeric_limits<std::size_t>::max(),
                    [&](std::size_t) -> dcp::plugin::CallResult<std::string> {
                        ++prepared;
                        return std::string("1");
                    },
                    [](std::size_t, ExecutionOutcome&&) -> std::optional<dcp::plugin::CallFailure> {
                        return std::nullopt;
                    }
                ),
            std::invalid_argument
        );
        return Success("rejected");
    });
    ExecutionRuntime runtime(std::move(handler), WithChildCalls([](BoundExecution, ExecutionDone) {
                                 ADD_FAILURE() << "超量惰性调用不能进入通信端口";
                                 return dcp::plugin::WorkflowCancellation{};
                             }));
    EXPECT_TRUE(Submit(runtime, "oversized-lazy-count").get().IsSucceeded());
    EXPECT_EQ(prepared, 0U);
}

TEST(ChildCallsTest, LazyCallStopsPreparationAtFirstConsumptionFailure)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::vector<int> prepared;
    std::vector<std::size_t> consumed;
    std::size_t issued = 0;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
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
        EXPECT_EQ(std::get<dcp::plugin::CallFailure>(summary[1]).message, "物理校验失败");
        EXPECT_TRUE(std::holds_alternative<dcp::plugin::CallNotDispatched>(summary[2]));
        return Success("完成");
    });
    ExecutionRuntime runtime(
        std::move(handler),
        WithActivity(
            WithChildCalls(
                [&](BoundExecution invocation, ExecutionDone done) {
                    EXPECT_EQ(gate->Active(), 0U);
                    ++issued;
                    const int value = std::stoi(dcp::test::PayloadBytes(invocation.input));
                    done(ExecutionOutcome::Succeeded(
                        dcp::execution_contract::PayloadEncoding::kJson, std::to_string(value * 2), {},
                        dcp::execution_contract::ExecutionReceipt{
                            kIntegerRelease, "double", "11111111-1111-4111-8111-111111111111"
                        }
                    ));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            gate
        )
    );
    EXPECT_TRUE(Submit(runtime, "lazy").get().IsSucceeded());
    EXPECT_EQ(issued, 2U);
}

TEST(ChildCallsTest, LazyPreparationReservesBytesBeforeNextItemAndRollsBackFirstFailure)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto admission = std::make_shared<dcp::plugin::RuntimeAdmission>(16, 8);
    std::size_t prepared = 0;
    std::size_t dispatched = 0;
    auto options = WorkflowOptions();
    options.admission = admission;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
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
    ExecutionRuntime runtime(
        std::move(handler), WithActivity(
                                WithChildCalls(
                                    [&](BoundExecution, ExecutionDone) {
                                        ++dispatched;
                                        return dcp::plugin::WorkflowCancellation{};
                                    },
                                    options
                                ),
                                gate
                            )
    );
    auto result = Submit(runtime, "lazy");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(dispatched, 0U);
}

TEST(ChildCallsTest, LazyCollectAllPreservesOutOfOrderReceiptsWithoutAccumulatingResultBytes)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::vector<std::pair<int, ExecutionDone>> pending;
    std::size_t issued = 0;
    auto options = WorkflowOptions();
    options.children.maxBatchResultSize = 2;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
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
    ExecutionRuntime runtime(
        std::move(handler),
        WithActivity(
            WithChildCalls(
                [&](BoundExecution invocation, ExecutionDone done) {
                    EXPECT_EQ(gate->Active(), 0U);
                    const auto value = std::stoi(dcp::test::PayloadBytes(invocation.input));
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
            ),
            gate
        )
    );
    auto result = Submit(runtime, "lazy");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(issued, 5U);
}

enum class LazyConsumption
{
    kReadOnly,
    kMove,
    kThrow,
    kStopAfterConsumption
};

class LazyResultRetentionTest : public ::testing::TestWithParam<LazyConsumption>
{
};

TEST_P(LazyResultRetentionTest, ConsumedItemReleasesItsBytesBeforeAnotherWindowReplyArrives)
{
    const auto consumption = GetParam();
    auto activity = std::make_shared<RuntimeActivity>(1);
    std::promise<ExecutionDone> firstReply;
    std::promise<ExecutionDone> secondReply;
    auto firstPending = firstReply.get_future();
    auto secondPending = secondReply.get_future();
    ExecutionDone first;
    ExecutionDone second;
    std::promise<void> firstConsumed;
    auto consumed = firstConsumed.get_future();
    std::atomic<int> consumptions{0};
    std::atomic<int> cancellations{0};
    auto options = WorkflowOptions();
    options.children.maxBatchResultSize = 1;
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
        const auto summary =
            context.ForPlugin("test.workflow")
                .Call(
                    "solve", 2,
                    [](std::size_t index) -> dcp::plugin::CallResult<std::string> { return std::to_string(index); },
                    [&](std::size_t index, ExecutionOutcome&& outcome) -> std::optional<dcp::plugin::CallFailure> {
                        ++consumptions;
                        EXPECT_EQ(activity->Active(), 1U);
                        if (!outcome.IsSucceeded()) {
                            return dcp::plugin::CallFailure{outcome.Code(), outcome.message, {}};
                        }
                        EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, std::to_string(index + 1));
                        if (consumption == LazyConsumption::kMove) {
                            auto owned = std::move(outcome);
                            EXPECT_TRUE(owned.IsSucceeded());
                        }
                        if (index == 0) {
                            firstConsumed.set_value();
                            if (consumption == LazyConsumption::kThrow) {
                                throw std::runtime_error("首项消费失败");
                            }
                        }
                        return std::nullopt;
                    },
                    {2, CallFailurePolicy::kCollectAll}
                );
        if (consumption == LazyConsumption::kThrow) {
            EXPECT_EQ(std::get<dcp::plugin::CallFailure>(summary[0]).code, ExecutionCode::kExecutionFailed);
        } else {
            EXPECT_EQ(
                std::get<dcp::execution_contract::ExecutionReceipt>(summary[0]).pluginInstanceId,
                "11111111-1111-4111-8111-111111111111"
            );
        }
        EXPECT_TRUE(std::holds_alternative<dcp::execution_contract::ExecutionReceipt>(summary[1]));
        return Success("已逐项归还额度");
    });
    ExecutionRuntime runtime(
        std::move(handler), WithActivity(
                                WithChildCalls(
                                    [&](BoundExecution invocation, ExecutionDone done) {
                                        if (dcp::test::PayloadBytes(invocation.input) == "0") {
                                            firstReply.set_value(std::move(done));
                                        } else {
                                            secondReply.set_value(std::move(done));
                                        }
                                        return dcp::plugin::WorkflowCancellation{[&cancellations] { ++cancellations; }};
                                    },
                                    options
                                ),
                                activity
                            )
    );
    dcp::test::ScopeExit drain([&] {
        runtime.RequestStop();
        if (firstPending.valid() && firstPending.wait_for(0ms) == std::future_status::ready) {
            first = firstPending.get();
        }
        if (secondPending.valid() && secondPending.wait_for(0ms) == std::future_status::ready) {
            second = secondPending.get();
        }
        first = {};
        second = {};
        dcp::test::RequireTestDrain(runtime.WaitStopped(), "惰性结果消费回归");
    });
    auto result = Submit(runtime, "lazy");
    ASSERT_EQ(firstPending.wait_for(1s), std::future_status::ready);
    ASSERT_EQ(secondPending.wait_for(1s), std::future_status::ready);
    first = firstPending.get();
    second = secondPending.get();
    first(Success("1"));
    first = {};
    ASSERT_EQ(consumed.wait_for(1s), std::future_status::ready);
    // 消费者返回且父会话重新让出 activity 后才交付第二项，固定旧正文跨等待保留的窗口。
    const auto waitingBy = std::chrono::steady_clock::now() + 1s;
    while (runtime.Snapshot().waiting == 0 && std::chrono::steady_clock::now() < waitingBy) {
        std::this_thread::yield();
    }
    ASSERT_EQ(runtime.Snapshot().waiting, 1U);
    if (consumption == LazyConsumption::kStopAfterConsumption) {
        runtime.RequestStop();
        ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
        EXPECT_EQ(result.get().Code(), ExecutionCode::kStopping);
        EXPECT_EQ(consumptions.load(), 1);
        EXPECT_TRUE(WaitUntil([&] { return cancellations.load() > 0; }));
        // 首项输入随其捕获归还；未返回的第二项仍保留自己的输入预留。
        EXPECT_EQ(runtime.Snapshot().inputSize, 1U);
        second(Success("2"));
        second = {};
        EXPECT_TRUE(runtime.WaitStopped());
        EXPECT_EQ(consumptions.load(), 1);
        EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
        return;
    }
    second(Success("2"));
    second = {};
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(consumptions.load(), 2);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

INSTANTIATE_TEST_SUITE_P(
    LazyConsumers, LazyResultRetentionTest,
    ::testing::Values(
        LazyConsumption::kReadOnly, LazyConsumption::kMove, LazyConsumption::kThrow,
        LazyConsumption::kStopAfterConsumption
    )
);

TEST(ChildCallsTest, LazyCallTerminationDoesNotLendStackCallbacksToLateReply)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    std::atomic<int> consumed{0};
    std::atomic<int> cancelled{0};
    auto handler = std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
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
    ExecutionRuntime runtime(
        std::move(handler), WithActivity(
                                WithChildCalls(
                                    [callback, &cancelled](BoundExecution, ExecutionDone done) {
                                        callback->set_value(std::move(done));
                                        return dcp::plugin::WorkflowCancellation{[&cancelled] { ++cancelled; }};
                                    },
                                    WorkflowOptions()
                                ),
                                gate
                            )
    );
    auto budget = Budget();
    budget.deadline = std::chrono::steady_clock::now() + 50ms;
    auto result = Submit(runtime, "lazy", budget);
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(WaitUntil([&] { return cancelled.load() == 1; }));
    late(Success("late"));
    late = {};
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(consumed.load(), 0);
}

TEST(ChildCallsTest, ResultReceptionBeforeActivityResumeRetainsZeroByteTaskTail)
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
    auto options = WorkflowOptions();
    auto files = std::make_shared<WorkflowFiles>();
    options.children.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    options.children.invokeTask = [activity, &entered, released, &submitted](
                                      dcp::TaskStreamChildRequest, dcp::payload::Payload input,
                                      dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done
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
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("compute", std::string{});
        }),
        WithActivity(options, activity)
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
    EXPECT_TRUE(WaitUntil([&] {
        const auto state = tracker->Find(taskId);
        return state && state->phase >= dcp::execution_contract::ExecutionPhase::kReturned;
    }));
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
    EXPECT_TRUE(WaitUntil([&] {
        const auto state = tracker->Find(taskId);
        return state && state->phase == dcp::execution_contract::ExecutionPhase::kDrained;
    }));
    const auto after = tracker->Find(taskId);
    ASSERT_TRUE(after);
    if (!after) {
        return;
    }
    EXPECT_EQ(after->phase, dcp::execution_contract::ExecutionPhase::kDrained);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(ChildCallsTest, NestedSameInstanceWithOneActivity)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    dcp::plugin::ExecutionRuntimeOptions options;
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 64 * 1024 * 1024);
    options.activity = gate;
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.executionTimeout = 0ms;
    });
    dcp::plugin::ExecutionRuntime compute(
        std::make_unique<Compute>([gate] {
            EXPECT_EQ(gate->Active(), 1U);
            return Success("leaf");
        }),
        options
    );
    ExecutionRuntime* current = nullptr;
    auto handler =
        std::make_unique<Workflow>([gate](const ExecutionRequest& request, const PluginExecutionContext& context) {
            EXPECT_EQ(gate->Active(), 1U);
            std::string child = "compute";
            if (request.operation == "root") {
                child = "nested";
            }
            auto result = context.ForPlugin(std::string("test.workflow")).Call(child, std::string{});
            EXPECT_EQ(gate->Active(), 1U);
            return result;
        });
    ExecutionRuntime runtime(
        std::move(handler),
        WithActivity(
            WithChildCalls(
                [&compute, &current](BoundExecution invocation, ExecutionDone done) {
                    // 模拟控制端在根冻结目录中将逻辑插件选择为正式发布。
                    invocation.assignment.selection.release = {"test.workflow", "1.0"};
                    auto budget = Budget();
                    budget.deadline = invocation.deadline;
                    if (invocation.assignment.selection.operation == "compute") {
                        const auto selection = dcp::PluginSelection{
                            invocation.assignment.selection.release, invocation.assignment.selection.operation
                        };
                        compute.CalculateAsync(
                            PreparedTask(dcp::test::AlgorithmRequest(std::move(invocation))), std::move(budget),
                            [done = std::move(done), selection](ExecutorOutcome result) mutable {
                                done(dcp::test::CompleteExecutorResult(
                                    std::move(result), selection, dcp::PayloadEncoding::kJson,
                                    "11111111-1111-4111-8111-111111111111"
                                ));
                            }
                        );
                    } else {
                        const auto selection = dcp::PluginSelection{
                            invocation.assignment.selection.release, invocation.assignment.selection.operation
                        };
                        current->CalculateAsync(
                            PreparedTask(dcp::test::AlgorithmRequest(std::move(invocation))), std::move(budget),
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
                WorkflowOptions()
            ),
            gate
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

TEST(ChildCallsTest, ActivityStopQueryRunsOutsideGateLock)
{
    RuntimeActivity gate(1);
    auto active = gate.Acquire([&gate] {
        EXPECT_EQ(gate.Active(), 0U);
        return false;
    });
    ASSERT_TRUE(active);
    EXPECT_FALSE(gate.Acquire([&gate] {
        EXPECT_EQ(gate.Active(), 1U);
        return true;
    }));
    EXPECT_EQ(gate.Active(), 1U);
    active.Reset();
    EXPECT_EQ(gate.Active(), 0U);
}

TEST(ChildCallsTest, ActivityLeaseMoveKeepsCreditUntilTheNewOwnerReleasesIt)
{
    RuntimeActivity gate(1);
    RuntimeActivity::Lease owner;
    {
        auto original = gate.Acquire({});
        owner = RuntimeActivity::Lease(std::move(original));
    }
    EXPECT_TRUE(owner);
    EXPECT_EQ(gate.Active(), 1U);
    std::atomic<bool> cancelWait{false};
    std::promise<void> waiting;
    auto entered = waiting.get_future();
    auto next = std::async(std::launch::async, [&] {
        waiting.set_value();
        return gate.Acquire([&] { return cancelWait.load(); });
    });
    entered.wait();
    const auto beforeRelease = next.wait_for(20ms);
    owner.Reset();
    owner.Reset();
    const auto afterRelease = next.wait_for(1s);
    EXPECT_EQ(beforeRelease, std::future_status::timeout);
    EXPECT_EQ(afterRelease, std::future_status::ready);
    cancelWait = true;
    auto resumed = next.get();
    EXPECT_TRUE(resumed);
    EXPECT_EQ(gate.Active(), 1U);
    resumed.Reset();
    EXPECT_EQ(gate.Active(), 0U);
}

TEST(ChildCallsTest, ActivityLeaseAssignmentReturnsThePreviousCreditAndCanOutliveTheGate)
{
    RuntimeActivity first(1);
    RuntimeActivity second(1);
    auto replaced = second.Acquire({});
    {
        auto transferred = first.Acquire({});
        replaced = std::move(transferred);
    }
    EXPECT_EQ(first.Active(), 1U);
    EXPECT_EQ(second.Active(), 0U);
    replaced.Reset();
    EXPECT_EQ(first.Active(), 0U);

    RuntimeActivity::Lease surviving;
    {
        RuntimeActivity temporary(1);
        surviving = temporary.Acquire({});
    }
    EXPECT_TRUE(surviving);
    surviving.Reset();
    EXPECT_FALSE(surviving);
}

TEST(ChildCallsTest, ThrowingActivityStopQueryDoesNotReserveCredit)
{
    RuntimeActivity gate(1);
    EXPECT_THROW(gate.Acquire([]() -> bool { throw std::runtime_error("停止查询失败"); }), std::runtime_error);
    EXPECT_EQ(gate.Active(), 0U);
    auto accepted = gate.Acquire({});
    EXPECT_TRUE(accepted);
    EXPECT_EQ(gate.Active(), 1U);
}

TEST(ChildCallsTest, ChildCallerBindingComesFromCurrentSession)
{
    const std::string taskId = "current-taskId";
    auto seen = std::make_shared<std::promise<std::string>>();
    auto actualCaller = seen->get_future();
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("child", std::string{});
        }),
        WithActivity(
            WithChildCalls(
                [seen](BoundExecution invocation, ExecutionDone done) {
                    seen->set_value(invocation.assignment.binding.taskId);
                    done(Success("bound"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            std::make_shared<RuntimeActivity>(1)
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

TEST(ChildCallsTest, InlineCompletionAndChildFailureAreOrdinaryResults)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("missing", std::string{});
            EXPECT_EQ(result.Code(), ExecutionCode::kNotFound);
            context.ReportProgress({"处理子错误", 1, 1});
            return Success("handled");
        }),
        WithActivity(
            WithChildCalls(
                [](BoundExecution, ExecutionDone done) {
                    done(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "子操作不存在"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            gate
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(Bytes(result.get()), "handled");
}

TEST(ChildCallsTest, CollectionCallUsesSingleInvokeAndPreservesInputOrder)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto completions = std::make_shared<std::vector<ExecutionDone>>();
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto results =
                context.ForPlugin(std::string("test.workflow"))
                    .Call("child", std::vector<std::string>(3), CallOptions{3, CallFailurePolicy::kCollectAll});
            EXPECT_EQ(results.size(), 3U);
            EXPECT_EQ(std::get<ExecutionSuccess>(results[0].value).resultData, "0");
            EXPECT_EQ(std::get<ExecutionSuccess>(results[1].value).resultData, "1");
            EXPECT_EQ(std::get<ExecutionSuccess>(results[2].value).resultData, "2");
            return Success("ordered");
        }),
        WithActivity(
            WithChildCalls(
                [completions, gate](BoundExecution, ExecutionDone done) {
                    EXPECT_EQ(gate->Active(), 0U);
                    completions->push_back(std::move(done));
                    if (completions->size() == 3) {
                        for (std::size_t index = 3; index > 0; --index) {
                            (*completions)[index - 1](Success(std::to_string(index - 1)));
                        }
                        completions->clear();
                    }
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            gate
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(Bytes(result.get()), "ordered");
}

TEST(ChildCallsTest, StopPendingDoesNotSubmitAfterInlineFailure)
{
    auto calls = std::make_shared<std::atomic<std::size_t>>(0);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto results =
                context.ForPlugin(std::string("test.workflow"))
                    .Call("child", std::vector<std::string>(5), CallOptions{4, CallFailurePolicy::kStopPending});
            EXPECT_EQ(results.size(), 5U);
            EXPECT_EQ(results[0].Code(), ExecutionCode::kExecutionFailed);
            EXPECT_EQ(results[1].Code(), ExecutionCode::kNotDispatched);
            return Success("stopped");
        }),
        WithActivity(
            WithChildCalls(
                [calls](BoundExecution, ExecutionDone done) {
                    ++*calls;
                    done(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "物理结果非法"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(calls->load(), 1U);
}

TEST(ChildCallsTest, SessionExhaustionRejectsNestedCallWithoutDeadlock)
{
    auto options = WorkflowOptions();
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(1, 64 * 1024 * 1024);
    ExecutionRuntime* current = nullptr;
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("nested", std::string{});
            EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
            return Success("capacity-rejected");
        }),
        WithActivity(
            WithChildCalls(
                [&current](BoundExecution invocation, ExecutionDone done) {
                    current->CalculateAsync(
                        PreparedTask(dcp::test::AlgorithmRequest(std::move(invocation))), Budget(),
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
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    current = &runtime;
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(ChildCallsTest, StopUnwindsParentWhileNonCooperativeComputeKeepsActivity)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    std::mutex mutex;
    std::condition_variable condition;
    bool release = false;
    auto entered = std::make_shared<std::promise<void>>();
    auto computing = entered->get_future();
    auto unwound = std::make_shared<std::atomic<bool>>(false);
    dcp::plugin::ExecutionRuntimeOptions options;
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 64 * 1024 * 1024);
    options.activity = gate;
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.executionTimeout = 0ms;
    });
    dcp::plugin::ExecutionRuntime compute(
        std::make_unique<Compute>([&mutex, &condition, &release, entered] {
            entered->set_value();
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [&release] { return release; });
            return Success("late");
        }),
        options
    );
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([unwound](const ExecutionRequest&, const PluginExecutionContext& context) {
            struct Scope
            {
                std::shared_ptr<std::atomic<bool>> unwound;
                ~Scope() { unwound->store(true); }
            } taskId{unwound};
            auto result = context.ForPlugin(std::string("test.workflow")).Call("compute", std::string{});
            ADD_FAILURE() << "根停止后不得恢复普通业务代码";
            return result;
        }),
        WithActivity(
            WithChildCalls(
                [&compute](BoundExecution invocation, ExecutionDone done) {
                    compute.CalculateAsync(
                        PreparedTask(dcp::test::AlgorithmRequest(std::move(invocation))), Budget(),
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
                WorkflowOptions()
            ),
            gate
        )
    );
    auto result = Submit(runtime, "root");
    const auto computingStatus = computing.wait_for(2s);
    runtime.RequestStop();
    const auto parentStatus = result.wait_for(500ms);
    const bool cleaned = WaitUntil([&] { return unwound->load(); });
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
    EXPECT_EQ(stopped.Code(), ExecutionCode::kStopping);
    EXPECT_TRUE(stopped.ExecutionMayContinue());
    EXPECT_TRUE(cleaned);
    EXPECT_EQ(active, 1U);
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(gate->Active(), 0U);
}

TEST(ChildCallsTest, ChildWaitPausesWatchdogUntilParentResumes)
{
    constexpr auto kWatchdog = 400ms;
    for (const bool waitForWatchdog : {false, true}) {
        SCOPED_TRACE(waitForWatchdog);
        auto budget = Budget();
        budget.deadline = std::chrono::steady_clock::now() + 3s;
        const auto deadline = budget.deadline;
        std::promise<ExecutionDone> dispatched;
        auto child = dispatched.get_future();
        std::promise<void> resumed;
        auto parentResumed = resumed.get_future();
        auto options = WorkflowOptions();
        dcp::plugin::test_fixture::ConfigureExecution(options, [kWatchdog](auto& configuration) {
            configuration.execution.executionTimeout = kWatchdog;
        });
        ExecutionRuntime runtime(
            std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
                auto result = context.ForPlugin("test.workflow").Call("solve", "{}");
                EXPECT_EQ(context.deadline, deadline);
                EXPECT_FALSE(context.StopRequested());
                resumed.set_value();
                if (waitForWatchdog) {
                    EXPECT_TRUE(WaitUntil([&] { return context.StopRequested(); }));
                }
                return result;
            }),
            WithChildCalls(
                [&](BoundExecution invocation, ExecutionDone done) {
                    EXPECT_EQ(invocation.deadline, deadline);
                    dispatched.set_value(std::move(done));
                    return [] {};
                },
                std::move(options)
            )
        );
        auto parent = Submit(runtime, "root", std::move(budget));
        ASSERT_EQ(child.wait_for(1s), std::future_status::ready);
        auto complete = child.get();
        // 从实际派发后再等一个看门狗周期，确保越过首次执行的看门狗期限。
        EXPECT_EQ(parent.wait_for(kWatchdog + 50ms), std::future_status::timeout);
        complete(Success("child"));
        complete = {};
        ASSERT_EQ(parentResumed.wait_for(1s), std::future_status::ready);
        ASSERT_EQ(parent.wait_for(1s), std::future_status::ready);
        auto result = parent.get();
        if (waitForWatchdog) {
            EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
            EXPECT_EQ(runtime.Snapshot().state, ExecutionRuntimeState::kFaulted);
        } else {
            ASSERT_TRUE(result.IsSucceeded());
            EXPECT_EQ(Bytes(result), "child");
            EXPECT_EQ(runtime.Snapshot().state, ExecutionRuntimeState::kRunning);
        }
    }
}

TEST(ChildCallsTest, DeadlineCancelsWaitAndLateCallbackOnlyOwnsCompletionCell)
{
    auto options = WorkflowOptions();
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = 30ms;
        configuration.execution.executionTimeout = 2s;
    });
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto invoked = callback->get_future();
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("slow", std::string{});
        }),
        WithActivity(
            WithChildCalls(
                [callback, cancelled](BoundExecution invocation, ExecutionDone done) {
                    EXPECT_LE(invocation.deadline, std::chrono::steady_clock::now() + 50ms);
                    callback->set_value(std::move(done));
                    return [cancelled] { cancelled->store(true); };
                },
                options
            ),
            std::make_shared<RuntimeActivity>(1)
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
    EXPECT_TRUE(WaitUntil([&] { return cancelled->load(); }));
    EXPECT_EQ(runtime.Snapshot().state, ExecutionRuntimeState::kRunning);
    runtime.RequestStop();
    EXPECT_FALSE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().waiting, 0U);
    late(Success("late"));
    late = {};
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().liveSessions, 0U);
}

TEST(ChildCallsTest, RawCallPreparesAndChecksBusinessResultWithActivity)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([gate](const ExecutionRequest&, const PluginExecutionContext& context) {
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
        WithActivity(
            WithChildCalls(
                [](BoundExecution invocation, ExecutionDone done) {
                    EXPECT_EQ(dcp::test::PayloadBytes(invocation.input), "7");
                    done(Success("encoded-result"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            gate
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(ChildCallsTest, RawCallPreservesChildFailureAndSkipsBusinessDecode)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    bool decoded = false;
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([&](const ExecutionRequest&, const PluginExecutionContext& context) {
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
        WithActivity(
            WithChildCalls(
                [](BoundExecution, ExecutionDone done) {
                    done(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子执行尚未退出", "保留原始诊断", 17, true));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            gate
        )
    );
    EXPECT_TRUE(Submit(runtime, "typed-failure").get().IsSucceeded());
    EXPECT_FALSE(decoded);
}

TEST(ChildCallsTest, FinalFailurePreservesChildContinuationAfterExceptionsAndResultPolicy)
{
    for (const bool childMayContinue : {false, true}) {
        SCOPED_TRACE(childMayContinue);
        for (const auto* operation : {"returned-failure", "exception", "unknown-exception", "oversized-success"}) {
            SCOPED_TRACE(operation);
            auto options = WorkflowOptions();
            ExecutionRuntime runtime(
                std::make_unique<Workflow>(
                    [childMayContinue](
                        const ExecutionRequest& request, const PluginExecutionContext& context
                    ) -> ExecutionOutcome {
                        const auto child = context.ForPlugin("test.integer").Call("double", "7");
                        EXPECT_EQ(child.ExecutionMayContinue(), childMayContinue);
                        if (request.operation == "exception") {
                            throw std::runtime_error("子调用后的业务解码失败");
                        }
                        if (request.operation == "unknown-exception") {
                            throw 17;
                        }
                        if (request.operation == "oversized-success") {
                            return Success("too large");
                        }
                        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "子调用后的业务合成失败");
                    }
                ),
                WithActivity(
                    WithChildCalls(
                        [childMayContinue](BoundExecution, ExecutionDone done) {
                            done(ExecutionOutcome::Failed(
                                ExecutionCode::kTimeout, "子执行尚未退出", {}, std::nullopt, childMayContinue
                            ));
                            return dcp::plugin::WorkflowCancellation{};
                        },
                        options
                    ),
                    std::make_shared<RuntimeActivity>(1)
                )
            );
            auto result = Submit(runtime, operation, Budget(), 2).get();
            EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
            EXPECT_EQ(result.ExecutionMayContinue(), childMayContinue);
        }
    }
}

TEST(ChildCallsTest, CompletionTailRetainsActivityAndLogicalSession)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto entered = std::make_shared<std::promise<void>>();
    auto callbackStarted = entered->get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    auto bodies = std::make_shared<std::atomic<int>>(0);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([bodies](const ExecutionRequest&, const PluginExecutionContext&) {
            ++*bodies;
            return Success("done");
        }),
        WithActivity(
            WithChildCalls(
                [](BoundExecution, ExecutionDone done) {
                    done(Success("unused"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            gate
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

TEST(ChildCallsTest, ParentFinalResultLimitDoesNotRestrictTheChildIntermediateResult)
{
    auto options = WorkflowOptions();
    options.children.maxBatchResultSize = 64;
    auto files = std::make_shared<WorkflowFiles>();
    options.children.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    options.children.invokeTask = [](dcp::TaskStreamChildRequest child, dcp::payload::Payload,
                                     dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done) {
        EXPECT_EQ(child.request.maxResultSize, 0U);
        dcp::test::TaskResultAdapter(std::move(done), std::move(receive))(Success(std::string(40, 'x')));
        return dcp::plugin::WorkflowCancellation{};
    };
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest& request, const PluginExecutionContext& context) {
            if (request.operation == "overflow") {
                return Success("bad");
            }
            auto intermediate = context.ForPlugin("test.workflow").Call("child", std::string{});
            EXPECT_TRUE(intermediate.IsSucceeded()) << intermediate.message;
            if (!intermediate.IsSucceeded()) {
                return intermediate;
            }
            EXPECT_EQ(std::get<ExecutionSuccess>(intermediate.value).resultData.size(), 40U);
            return Success("ok");
        }),
        WithActivity(options, std::make_shared<RuntimeActivity>(1))
    );
    EXPECT_TRUE(Submit(runtime, "root", Budget(), 2).get().IsSucceeded());
    EXPECT_EQ(Submit(runtime, "overflow", Budget(), 2).get().Code(), ExecutionCode::kExecutionFailed);
}

TEST(ChildCallsTest, RejectsChildResultBeyondBatchCapacityAndOversizedBatchInput)
{
    auto options = WorkflowOptions();
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.maxCallInputBytes = 3;
    });
    options.children.maxBatchResultSize = 2;
    auto files = std::make_shared<WorkflowFiles>();
    options.children.files = std::shared_ptr<dcp::storage::FileStore>(files, files->store.get());
    options.children.invokeTask = [files](
                                      dcp::TaskStreamChildRequest metadata, dcp::payload::Payload,
                                      dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done
                                  ) {
        EXPECT_EQ(metadata.request.maxResultSize, 0U);
        dcp::payload::Payload result(std::string("123"));
        auto begun = receive(dcp::PayloadEncoding::kJson, result.ByteSize());
        const auto* failure = std::get_if<dcp::storage::FileFailure>(&begun);
        EXPECT_NE(failure, nullptr);
        EXPECT_EQ(files->store->Snapshot().usedSize, 0U);
        done(dcp::TaskOutcome::Failed(
            ExecutionCode::kExecutionFailed, failure ? failure->message : "测试结果超出集合容量"
        ));
        return dcp::plugin::WorkflowCancellation{};
    };
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            const auto caller = context.ForPlugin(std::string("test.workflow"));
            EXPECT_EQ(caller.Call("large-result", std::string{}).Code(), ExecutionCode::kUnavailable);
            EXPECT_THROW(caller.Call("large-input", std::string("1234")), std::invalid_argument);
            EXPECT_THROW(caller.Call("empty", std::vector<std::string>{}, CallOptions{0}), std::invalid_argument);
            return Success("ok");
        }),
        WithActivity(options, std::make_shared<RuntimeActivity>(1))
    );
    auto budget = Budget();
    auto result = Submit(runtime, "root", budget);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(ChildCallsTest, BoundsAllRetainedBatchResultsTogether)
{
    auto options = WorkflowOptions();
    options.children.maxBatchResultSize = 3;
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto results = context.ForPlugin(std::string("test.workflow"))
                               .Call("child", std::vector<std::string>(2), CallOptions{2});
            EXPECT_EQ(std::get<ExecutionSuccess>(results[0].value).resultData, "12");
            EXPECT_EQ(results[1].Code(), ExecutionCode::kUnavailable);
            return Success("bounded");
        }),
        WithActivity(
            WithChildCalls(
                [](BoundExecution, ExecutionDone done) {
                    done(Success("12"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
}

TEST(ChildCallsTest, RootAndChildInputsShareOneRetainedInputBudget)
{
    auto options = WorkflowOptions();
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 6);
    auto invoked = std::make_shared<std::atomic<int>>(0);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("child", std::string("12345"));
        }),
        WithActivity(
            WithChildCalls(
                [invoked](BoundExecution, ExecutionDone done) {
                    ++*invoked;
                    done(Success("unexpected"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.input = dcp::payload::Payload(std::string("rr"));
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

TEST(ChildCallsTest, WaitingParentAndNewRootCannotEachSpendTheSameInputQuota)
{
    auto options = WorkflowOptions();
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 6);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto invoked = std::make_shared<std::atomic<int>>(0);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest& request, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call(request.operation, std::string("cc"));
        }),
        WithActivity(
            WithChildCalls(
                [callback, invoked](BoundExecution invocation, ExecutionDone done) {
                    ++*invoked;
                    if (invocation.assignment.selection.operation == "first") {
                        callback->set_value(std::move(done));
                    } else {
                        done(Success("unexpected"));
                    }
                    return dcp::plugin::WorkflowCancellation{};
                },
                options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto start = [&runtime](std::string operation) {
        auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
        auto result = promise->get_future();
        auto request = Request(std::move(operation));
        request.input = dcp::payload::Payload(std::string("rr"));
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

TEST(ChildCallsTest, ChildInputReservationSurvivesParentTimeoutUntilCallbackCaptureIsReleased)
{
    auto options = WorkflowOptions();
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 3);
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = 30ms;
    });
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("slow", std::string("cc"));
        }),
        WithActivity(
            WithChildCalls(
                [callback](BoundExecution, ExecutionDone done) {
                    callback->set_value(std::move(done));
                    return dcp::plugin::WorkflowCancellation{};
                },
                options
            ),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = promise->get_future();
    auto request = Request("root");
    request.input = dcp::payload::Payload(std::string("r"));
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

TEST(ChildCallsTest, StopQueryFailureWhileWaitingUnwindsInsteadOfContinuingWithoutActivity)
{
    auto options = WorkflowOptions();
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = 30ms;
    });
    auto queried = std::make_shared<std::atomic<bool>>(false);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto gate = std::make_shared<RuntimeActivity>(1);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            try {
                auto result = context.ForPlugin(std::string("test.workflow")).Call("slow", std::string{});
                ADD_FAILURE() << "停止查询故障后不能恢复普通业务代码";
                return result;
            } catch (const std::exception&) {
                ADD_FAILURE() << "等待期间不能把停止查询异常交给业务继续运行";
                return Success("unsafe");
            }
        }),
        WithActivity(
            WithChildCalls(
                [queried, callback](BoundExecution, ExecutionDone done) {
                    callback->set_value(std::move(done));
                    queried->store(true);
                    return dcp::plugin::WorkflowCancellation{};
                },
                options
            ),
            gate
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
    EXPECT_FALSE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().waiting, 0U);
    EXPECT_EQ(runtime.Snapshot().resumeQueued, 0U);
    EXPECT_EQ(gate->Active(), 0U);
    late(Success("late"));
    late = {};
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(ChildCallsTest, StopWhileQueuedForActivityCancelsOutstandingChildrenAndReportsContinuation)
{
    auto gate = std::make_shared<RuntimeActivity>(1);
    auto childActivity = std::make_shared<RuntimeActivity::Lease>();
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    auto cancelled = std::make_shared<std::atomic<int>>(0);
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto outcomes = context.ForPlugin(std::string("test.workflow"))
                                .Call("child", std::vector<std::string>{"first", "second"}, CallOptions{2});
            return std::move(outcomes.front());
        }),
        WithActivity(
            WithChildCalls(
                [gate, childActivity, callback, cancelled](BoundExecution invocation, ExecutionDone done) {
                    if (dcp::test::PayloadBytes(invocation.input) == "first") {
                        done(Success("first-done"));
                        return dcp::plugin::WorkflowCancellation{};
                    }
                    *childActivity = gate->Acquire({});
                    EXPECT_TRUE(*childActivity);
                    callback->set_value(std::move(done));
                    return dcp::plugin::WorkflowCancellation{[cancelled] { ++*cancelled; }};
                },
                WorkflowOptions()
            ),
            gate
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
    EXPECT_TRUE(WaitUntil([&] { return cancelled->load() == 1; }));
    const auto requested = cancelled->load();
    const auto stillActive = gate->Active();
    childActivity->Reset();
    late(Success("late"));
    late = {};
    EXPECT_EQ(queued, 1U);
    ASSERT_EQ(stopped, std::future_status::ready);
    auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kStopping);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(requested, 1);
    EXPECT_EQ(stillActive, 1U);
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().resumeQueued, 0U);
}

TEST(ChildCallsTest, SharedAdmissionAloneDefinesTheMechanismSessionCapacity)
{
    constexpr std::size_t kSessionCount = 65;
    auto options = WorkflowOptions();
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(kSessionCount, 1);
    std::promise<void> release;
    auto released = release.get_future().share();
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([released](const ExecutionRequest&, const PluginExecutionContext&) {
            released.wait();
            return Success("ok");
        }),
        WithActivity(
            WithChildCalls([](BoundExecution, ExecutionDone) { return dcp::plugin::WorkflowCancellation{}; }, options),
            std::make_shared<RuntimeActivity>(1)
        )
    );
    bool wasReleased = false;
    dcp::test::ScopeExit unblock([&] {
        if (!wasReleased) {
            release.set_value();
        }
    });
    std::vector<std::future<ExecutorOutcome>> results;
    results.reserve(kSessionCount);
    for (std::size_t index = 0; index < kSessionCount; ++index) {
        results.push_back(Submit(runtime, "root"));
    }
    EXPECT_EQ(runtime.Snapshot().liveSessions, kSessionCount);
    EXPECT_EQ(options.admission->Snapshot().sessions, kSessionCount);
    release.set_value();
    wasReleased = true;
    for (auto& result : results) {
        ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
        EXPECT_TRUE(result.get().IsSucceeded());
    }
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(options.admission->Snapshot().sessions, 0U);
}

TEST(ChildCallsTest, ComputeAndWaitingWorkflowShareSessionsAndRetainedInputs)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    auto admission = std::make_shared<dcp::plugin::RuntimeAdmission>(1, 8);
    auto callback = std::make_shared<std::promise<ExecutionDone>>();
    auto pending = callback->get_future();
    dcp::plugin::ExecutionRuntimeOptions workflowOptions;
    workflowOptions.admission = admission;
    ExecutionRuntime workflow(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            return context.ForPlugin(std::string("test.workflow")).Call("compute", std::string("abc"));
        }),
        WithActivity(
            WithChildCalls(
                [callback](BoundExecution, ExecutionDone done) {
                    callback->set_value(std::move(done));
                    return dcp::plugin::WorkflowCancellation{};
                },
                workflowOptions
            ),
            activity
        )
    );
    dcp::plugin::ExecutionRuntimeOptions computeOptions;
    computeOptions.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 64 * 1024 * 1024);
    computeOptions.admission = admission;
    computeOptions.activity = activity;
    dcp::plugin::test_fixture::ConfigureExecution(computeOptions, [&](auto& configuration) {
        configuration.execution.executionTimeout = 0ms;
    });
    dcp::plugin::ExecutionRuntime compute(std::make_unique<Compute>([] { return Success("leaf"); }), computeOptions);
    auto finished = std::make_shared<std::promise<ExecutorOutcome>>();
    auto result = finished->get_future();
    auto request = Request("root");
    request.input = dcp::payload::Payload(std::string("root"));
    workflow.CalculateAsync(std::move(request), Budget(), [finished](ExecutorOutcome outcome) {
        finished->set_value(std::move(outcome));
    });
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    EXPECT_EQ(admission->Snapshot().sessions, 1U);
    EXPECT_EQ(admission->Snapshot().inputSize, 7U);
    // 等待祖先仍占逻辑会话，虽然 activity 已归还；零字节 Compute 也不能绕过实例会话上限。
    std::optional<ExecutorOutcome> rejected;
    compute.CalculateAsync(
        PreparedTask(ExecutionRequest{"root", "compute", {}}), Budget(),
        [&](ExecutorOutcome outcome) { rejected = std::move(outcome); }
    );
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

TEST(ChildCallsTest, RawCollectionPreservesIndicesWithInlineOutOfOrderCompletion)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    std::vector<std::pair<std::string, ExecutionDone>> pending;
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([activity](const ExecutionRequest&, const PluginExecutionContext& context) {
            EXPECT_EQ(activity->Active(), 1U);
            const auto values = context.ForPlugin(std::string("test.integer"))
                                    .Call("double", std::vector<std::string>{"2", "1", "3"}, {3});
            EXPECT_EQ(activity->Active(), 1U);
            EXPECT_EQ(std::stoi(std::get<ExecutionSuccess>(values[0].value).resultData), 4);
            EXPECT_EQ(std::stoi(std::get<ExecutionSuccess>(values[1].value).resultData), 2);
            EXPECT_EQ(std::stoi(std::get<ExecutionSuccess>(values[2].value).resultData), 6);
            return Success("ordered");
        }),
        WithActivity(
            WithChildCalls(
                [&](BoundExecution invocation, ExecutionDone done) {
                    EXPECT_EQ(activity->Active(), 0U);
                    pending.emplace_back(dcp::test::PayloadBytes(invocation.input), std::move(done));
                    if (pending.size() == 3) {
                        for (const auto index : {2U, 0U, 1U}) {
                            pending[index].second(Success(std::to_string(std::stoi(pending[index].first) * 2)));
                            pending[index].second = {};
                        }
                    }
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            activity
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(ChildCallsTest, BusinessDecodeFailureStopsFollowingLazyDispatch)
{
    auto activity = std::make_shared<RuntimeActivity>(1);
    std::atomic<int> dispatched{0};
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([activity](const ExecutionRequest&, const PluginExecutionContext& context) {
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
        WithActivity(
            WithChildCalls(
                [&dispatched](BoundExecution, ExecutionDone done) {
                    ++dispatched;
                    done(Success("invalid"));
                    return dcp::plugin::WorkflowCancellation{};
                },
                WorkflowOptions()
            ),
            activity
        )
    );
    auto result = Submit(runtime, "root");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(dispatched.load(), 1);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(ChildCallsTest, SharedAdmissionCoversBudgetCaptureDestruction)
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
    dcp::plugin::ExecutionRuntimeOptions options;
    options.admission = std::make_shared<dcp::plugin::RuntimeAdmission>(64, 64 * 1024 * 1024);
    options.admission = admission;
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.executionTimeout = 0ms;
    });
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = 20ms;
    });
    dcp::plugin::ExecutionRuntime runtime(std::make_unique<Compute>([] { return Success("done"); }), options);
    auto budget = Budget();
    budget.stopRequested = [cleanup] { return false; };
    cleanup.reset();
    auto request = Request("compute");
    request.input = dcp::payload::Payload(std::string("held"));
    std::promise<ExecutorOutcome> complete;
    auto result = complete.get_future();
    runtime.CalculateAsync(std::move(request), std::move(budget), [&complete](ExecutorOutcome value) {
        complete.set_value(std::move(value));
    });
    bool wasReleased = false;
    const auto releaseCapture = [&] {
        if (!wasReleased) {
            wasReleased = true;
            release.set_value();
        }
    };
    dcp::test::ScopeExit releaseOnExit([&] {
        releaseCapture();
        runtime.RequestStop();
        const auto drainedBy = std::chrono::steady_clock::now() + 1s;
        bool drained = false;
        do {
            drained = runtime.WaitStopped();
            if (!drained) {
                std::this_thread::sleep_for(1ms);
            }
        } while (!drained && std::chrono::steady_clock::now() < drainedBy);
        dcp::test::RequireTestDrain(drained, "Workflow预算捕获析构尾部");
    });
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(admission->Snapshot().sessions, 1U);
    // 原始正文已经消费并销毁；预算回调析构只保留真实退出的会话凭证。
    EXPECT_EQ(admission->Snapshot().inputSize, 0U);
    runtime.RequestStop();
    EXPECT_FALSE(runtime.WaitStopped());
    releaseCapture();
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

TEST(ChildCallsTest, NativeFileResultWaitsForParentActivityBeforeBusinessConsumption)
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
    auto options = WorkflowOptions();
    options.children.files = files;
    options.children.invokeTask = [activity, &bytes, &received, released](
                                      dcp::TaskStreamChildRequest metadata, dcp::payload::Payload input,
                                      dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done
                                  ) {
        EXPECT_EQ(activity->Active(), 0U);
        EXPECT_EQ((*metadata.request.inputSize), input.ByteSize());
        dcp::payload::Payload candidate(bytes);
        auto started = receive(encoding, bytes.size());
        auto& receiver = std::get<dcp::payload::PayloadReceiver>(started);
        EXPECT_FALSE(receiver.Write(std::string_view(bytes).substr(0, dcp::payload::kChunkBytes)));
        EXPECT_FALSE(receiver.Write(std::string_view(bytes).substr(dcp::payload::kChunkBytes)));
        auto result = receiver.Finish();
        auto resultPayload = std::get<dcp::payload::Payload>(std::move(result));
        EXPECT_FALSE(resultPayload.IsMemory());
        auto childActivity = activity->Acquire([] { return false; });
        EXPECT_TRUE(childActivity);
        done(dcp::TaskOutcome::Succeeded(
            encoding, std::move(resultPayload), "子任务已交付",
            {{"test.workflow", "1.0"}, metadata.operation.operation, "11111111-1111-4111-8111-111111111111"}
        ));
        received.set_value();
        released.wait();
        childActivity.Reset();
        return dcp::plugin::WorkflowCancellation{};
    };
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([activity, &bytes](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("solve", std::string{});
            EXPECT_TRUE(result.IsSucceeded()) << result.message;
            EXPECT_EQ(activity->Active(), 1U);
            EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, bytes);
            return Success("父业务已消费");
        }),
        WithActivity(options, activity)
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

TEST(ChildCallsTest, NativeResultCapacityIsRejectedBeforeReceiverAllocation)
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
    auto options = WorkflowOptions();
    options.children.files = files;
    options.children.maxBatchResultSize = 3;
    options.children.invokeTask = [](dcp::TaskStreamChildRequest, dcp::payload::Payload,
                                     dcp::TaskPayloadReceiverFactory receive, dcp::TaskDone done) {
        const auto encoding = dcp::PayloadEncoding::kJson;
        dcp::payload::Payload result(std::string("1234"));
        auto started = receive(encoding, 4);
        EXPECT_TRUE(std::holds_alternative<dcp::storage::FileFailure>(started));
        done(dcp::TaskOutcome::Failed(ExecutionCode::kTransportFailure, "接收端拒绝后关闭"));
        return dcp::plugin::WorkflowCancellation{};
    };
    ExecutionRuntime runtime(
        std::make_unique<Workflow>([](const ExecutionRequest&, const PluginExecutionContext& context) {
            auto result = context.ForPlugin(std::string("test.workflow")).Call("solve", std::string{});
            EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
            return Success("容量拒绝已处理");
        }),
        WithActivity(options, std::make_shared<RuntimeActivity>(1))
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
