#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <new>
#include <string>
#include <thread>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/InputContract.h"
#include "acoustic/TlSolver.h"
#include "support/acoustic/AllocationTracker.h"
#include "support/acoustic/SectionTestSupport.h"

namespace {
using namespace dcp::acoustic;

nlohmann::json ReadReference(const std::string& name)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/" + name + ".json");
    if (!stream) {
        throw std::runtime_error("数值参考夹具不存在：" + name);
    }
    nlohmann::json value;
    stream >> value;
    return value;
}

SectionField SolveTask(const SectionInput& task, const SolverControl& control = {})
{
    auto output = TlSolver::Solve(task, control);
    if (const auto* failure = std::get_if<SolverFailure>(&output)) {
        throw std::runtime_error(failure->message);
    }
    return std::move(std::get<SectionField>(output));
}

class TlReferenceTest : public ::testing::TestWithParam<const char*>
{
};

TEST_P(TlReferenceTest, MatchesOriginalSingleThreadCoordinatesAndAllTlValues)
{
    const auto reference = ReadReference(GetParam());
    const auto task = test_support::InputFromReference(reference.at("input"));
    const auto result = SolveTask(task);
    const auto& expected = reference.at("expected");
    EXPECT_EQ(result.rangeM, expected.at("rangeM").get<std::vector<double>>());
    EXPECT_EQ(result.depthM, expected.at("depthM").get<std::vector<double>>());
    EXPECT_EQ(result.tlDb, expected.at("tlDb").get<std::vector<double>>());
    EXPECT_DOUBLE_EQ(result.minTlDb, expected.at("minTlDb").get<double>());
    EXPECT_DOUBLE_EQ(result.displayMinTlDb, expected.at("displayMinTlDb").get<double>());
}
TEST_P(TlReferenceTest, ParallelThreadCountsKeepFrozenReferenceWithinDeclaredError)
{
    const auto reference = ReadReference(GetParam());
    const auto input = test_support::InputFromReference(reference.at("input"));
    const auto expected = reference.at("expected").at("tlDb").get<std::vector<double>>();
    double maximumError = 0.0;
    for (const std::size_t threads : {1U, 2U, 4U, 8U}) {
        SolverControl control;
        control.maxThreads = threads;
        const auto result = SolveTask(input, control);
        ASSERT_EQ(result.tlDb.size(), expected.size());
        for (std::size_t index = 0; index < expected.size(); ++index) {
            maximumError = std::max(maximumError, std::abs(result.tlDb[index] - expected[index]));
        }
        EXPECT_LE(maximumError, 0.01) << "参考=" << GetParam() << " 线程=" << threads;
    }
    RecordProperty("maxThreadTlErrorDb", maximumError);
}

INSTANTIATE_TEST_SUITE_P(
    OriginalGlobal, TlReferenceTest,
    ::testing::Values(
        "Incoherent", "Coherent", "SemiCoherent", "VerticalShort", "VerticalLong", "LegacyBeamBAngles", "Rays1001",
        "AbsorptionThorp", "AbsorptionFrancoisGarrison", "InterpolationCubic", "InterpolationN2", "SurfaceRigid",
        "BottomRigid", "BottomVacuum", "BeamGeometricRay", "BeamGaussianRay", "BeamGaussianSimple",
        "BeamCervenyCartesian"
    )
);

TEST(TlSolverTest, RejectsNonFiniteShapeUncoveredSourceAndOversizedInputBeforeEngine)
{
    const auto base = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    auto task = base;
    task.frequencyHz = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(TlSolver::Solve(task)));
    task = base;
    task.medium.soundSpeed.speedMps.pop_back();
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(TlSolver::Solve(task)));
    task = base;
    task.sourceDepthM = 1001.0;
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(TlSolver::Solve(task)));
    task = base;
    task.grid.rangeCount = 10000000;
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(TlSolver::Solve(task)));
}

TEST(TlSolverTest, ComputesThinAxesWithoutMirrorIndexOverflowAndKeepsActualCoordinates)
{
    auto task = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    task.grid.rangeCount = 2;
    task.grid.depthCount = 1;
    task.grid.startDepthM = 500.0;
    task.grid.endDepthM = 500.0;
    const auto result = SolveTask(task);
    EXPECT_EQ(result.rangeM, (std::vector<double>{0.0, 5000.0}));
    EXPECT_EQ(result.depthM, (std::vector<double>{500.0}));
    ASSERT_EQ(result.tlDb.size(), 2U);
    EXPECT_TRUE(std::all_of(result.tlDb.begin(), result.tlDb.end(), [](double value) { return std::isfinite(value); }));
}

TEST(TlSolverTest, RejectsWorkBudgetAndReturnsCanceledWithoutLeavingBackgroundThreads)
{
    const auto task = test_support::InputFromReference(ReadReference("VerticalLong").at("input"));
    SolverControl control;
    control.maxWorkBytes = 1;
    const auto beforeAllocation = TlSolver::Solve(task, control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(beforeAllocation));
    EXPECT_EQ(std::get<SolverFailure>(beforeAllocation).code, SolverFailureCode::kInputCapacityExceeded);
    control = {};
    control.shouldStop = [] { return true; };
    const auto canceled = TlSolver::Solve(task, control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(canceled));
    EXPECT_EQ(std::get<SolverFailure>(canceled).code, SolverFailureCode::kCanceled);
    EXPECT_NO_THROW(SolveTask(task));
}

TEST(TlSolverTest, ConcurrentObjectsOwnIndependentEnvironmentAndResults)
{
    const auto task = test_support::InputFromReference(ReadReference("Coherent").at("input"));
    auto first = std::async(std::launch::async, [&task] { return SolveTask(task); });
    auto second = std::async(std::launch::async, [&task] { return SolveTask(task); });
    const auto a = first.get();
    const auto b = second.get();
    EXPECT_EQ(a.tlDb, b.tlDb);
    EXPECT_NE(a.tlDb.data(), b.tlDb.data());
}

TEST(TlSolverTest, HandlesDeepWaterWith102DynamicLayersAndNonDivisibleActualAxes)
{
    auto task = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    task.grid = {0.0, 5432.1, 19, 0.0, 3500.0, 23};
    task.solver.boxRangeM = 6432.1;
    task.solver.boxDepthM = 4000.0;
    task.solver.rayCount = 101;
    task.solver.stepM = 50.0;
    auto& speed = task.medium.soundSpeed;
    speed.rangeM = {-1000.0, 7000.0};
    speed.depthM.clear();
    speed.speedMps.clear();
    for (std::size_t index = 0; index < 102; ++index) {
        speed.depthM.push_back(4000.0 * static_cast<double>(index) / 101.0);
        speed.speedMps.push_back(1500.0);
        speed.speedMps.push_back(1500.0);
    }
    task.medium.bathymetry = {{}, {3500.0}};
    const auto result = SolveTask(task);
    ASSERT_EQ(result.rangeM.size(), 19U);
    ASSERT_EQ(result.depthM.size(), 23U);
    EXPECT_DOUBLE_EQ(result.rangeM.back(), 5432.1);
    EXPECT_DOUBLE_EQ(result.depthM.back(), 3500.0);
    EXPECT_TRUE(std::all_of(result.tlDb.begin(), result.tlDb.end(), [](double value) { return std::isfinite(value); }));
}
TEST(TlSolverTest, HandlesShallowEnvironmentAndBoundedParallelExecution)
{
    auto task = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    task.sourceDepthM = 50.0;
    task.grid = {0.0, 1234.5, 13, 0.0, 150.0, 15};
    task.solver.boxRangeM = 2234.5;
    task.solver.boxDepthM = 650.0;
    task.solver.rayCount = 201;
    task.solver.stepM = 15.0;
    task.medium.soundSpeed = {{}, {0.0, 650.0}, {1500.0, 1500.0}};
    task.medium.bathymetry = {{}, {150.0}};
    SolverControl control;
    control.maxThreads = 2;
    const auto result = SolveTask(task, control);
    ASSERT_EQ(result.tlDb.size(), 195U);
    EXPECT_DOUBLE_EQ(result.rangeM.back(), 1234.5);
    EXPECT_DOUBLE_EQ(result.depthM.back(), 150.0);
    EXPECT_TRUE(std::all_of(result.tlDb.begin(), result.tlDb.end(), [](double value) { return std::isfinite(value); }));
}
TEST(TlSolverTest, MovedInputAndReturnedFieldOwnIndependentLifetimes)
{
    auto input = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    auto output = TlSolver::Solve(std::move(input));
    ASSERT_TRUE(std::holds_alternative<SectionField>(output));
    input = {};
    auto field = std::get<SectionField>(std::move(output));
    output = SolverFailure{SolverFailureCode::kCanceled, "已释放临时结果"};
    EXPECT_EQ(field.tlDb, ReadReference("Incoherent").at("expected").at("tlDb").get<std::vector<double>>());
    EXPECT_DOUBLE_EQ(
        field.effectiveParameters.stepM,
        static_cast<float>(ReadReference("Incoherent").at("input").at("deltas").get<double>())
    );
}
TEST(TlSolverTest, StopFailuresJoinAllWorkersAndAllocationFailurePropagates)
{
    const auto input = test_support::InputFromReference(ReadReference("VerticalLong").at("input"));
    SolverControl control;
    control.maxThreads = 4;
    std::atomic<std::size_t> calls{0};
    control.shouldStop = [&] {
        if (++calls > 20) {
            throw std::runtime_error("停止回调失败");
        }
        return false;
    };
    const auto failed = TlSolver::Solve(input, control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(failed));
    EXPECT_EQ(std::get<SolverFailure>(failed).code, SolverFailureCode::kNumericalError);
    const auto finishedCalls = calls.load();
    EXPECT_NO_THROW(SolveTask(input));
    EXPECT_EQ(calls.load(), finishedCalls);
    control.shouldStop = []() -> bool { throw std::bad_alloc(); };
    EXPECT_THROW(TlSolver::Solve(input, control), std::bad_alloc);
    control.shouldStop = []() -> bool { throw 1; };
    EXPECT_EQ(std::get<SolverFailure>(TlSolver::Solve(input, control)).code, SolverFailureCode::kNumericalError);
}
TEST(TlSolverTest, ConcurrentStopCallbacksPreserveAllocationFailureAndJoinBeforeReturn)
{
    const auto input = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    for (const bool allocationFailure : {false, true}) {
        std::atomic<std::size_t> calls{0};
        std::atomic<std::size_t> activeCallbacks{0};
        std::promise<void> secondEntered;
        auto bothEntered = secondEntered.get_future();
        std::promise<void> cancelReturning;
        auto canceled = cancelReturning.get_future();
        SolverControl control;
        control.maxThreads = 2;
        control.shouldStop = [&] {
            if (++calls == 1) {
                return false;
            }
            struct CallbackExit
            {
                std::atomic<std::size_t>& active;
                ~CallbackExit() { --active; }
            };
            const auto active = ++activeCallbacks;
            const CallbackExit exited{activeCallbacks};
            if (active == 1) {
                if (bothEntered.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
                    throw std::runtime_error("第二个计算线程未进入停止回调");
                }
                cancelReturning.set_value();
                return true;
            }
            secondEntered.set_value();
            if (canceled.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
                throw std::runtime_error("首个停止回调未请求取消");
            }
            if (allocationFailure) {
                throw std::bad_alloc();
            }
            throw std::runtime_error("并发停止回调失败");
        };
        if (allocationFailure) {
            EXPECT_THROW(TlSolver::Solve(input, control), std::bad_alloc);
        } else {
            const auto result = TlSolver::Solve(input, control);
            ASSERT_TRUE(std::holds_alternative<SolverFailure>(result));
            const auto code = std::get<SolverFailure>(result).code;
            EXPECT_TRUE(code == SolverFailureCode::kCanceled || code == SolverFailureCode::kNumericalError);
        }
        EXPECT_EQ(activeCallbacks.load(), 0U);
        EXPECT_EQ(calls.load(), 3U);
        const auto completedCalls = calls.load();
        EXPECT_NO_THROW(SolveTask(input));
        EXPECT_EQ(calls.load(), completedCalls);
    }
}
TEST(TlSolverTest, ThreadLaunchFailureJoinsWorkersAndPreservesAllocationFailure)
{
    const auto input = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    SolverControl control;
    control.maxThreads = 3;
    {
        const test_support::ThreadLaunchFailureScope launches(0);
        EXPECT_NO_THROW(SolveTask(input, control));
        ASSERT_EQ(launches.Attempts(), 2U) << "测试必须命中 std::thread 的真实 pthread_create 调用";
    }
    for (const bool allocationFailure : {false, true}) {
        std::atomic<std::size_t> calls{0};
        std::atomic<std::size_t> activeCallbacks{0};
        std::atomic<bool> callbackEntered{false};
        std::atomic<bool> launchRejected{false};
        bool synchronized = false;
        control.shouldStop = [&] {
            if (++calls == 1) {
                return false;
            }
            struct CallbackExit
            {
                std::atomic<std::size_t>& active;
                ~CallbackExit() { --active; }
            };
            ++activeCallbacks;
            const CallbackExit exited{activeCallbacks};
            callbackEntered.store(true);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!launchRejected.load() && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            if (!launchRejected.load()) {
                throw std::runtime_error("第二次线程启动未到达拒绝边界");
            }
            if (allocationFailure) {
                throw std::bad_alloc();
            }
            return true;
        };
        {
            const test_support::ThreadLaunchFailureScope launches(2, [&] {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!callbackEntered.load() && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::yield();
                }
                synchronized = callbackEntered.load();
                launchRejected.store(true);
            });
            if (allocationFailure) {
                EXPECT_THROW(TlSolver::Solve(input, control), std::bad_alloc);
            } else {
                const auto result = TlSolver::Solve(input, control);
                ASSERT_TRUE(std::holds_alternative<SolverFailure>(result));
                EXPECT_EQ(std::get<SolverFailure>(result).code, SolverFailureCode::kNumericalError);
            }
            EXPECT_EQ(launches.Attempts(), 2U);
        }
        EXPECT_TRUE(synchronized);
        EXPECT_EQ(activeCallbacks.load(), 0U);
        EXPECT_EQ(calls.load(), 2U);
        const auto completedCalls = calls.load();
        control.shouldStop = {};
        const test_support::ThreadLaunchFailureScope reused(0);
        EXPECT_NO_THROW(SolveTask(input, control));
        EXPECT_EQ(reused.Attempts(), 2U);
        EXPECT_EQ(calls.load(), completedCalls);
    }
}
TEST(TlSolverTest, CancellationDuringParallelWorkQuiescesBeforeReturn)
{
    const auto input = test_support::InputFromReference(ReadReference("VerticalLong").at("input"));
    std::atomic<std::size_t> calls{0};
    SolverControl control;
    control.maxThreads = 4;
    control.shouldStop = [&] { return ++calls > 40; };
    const auto result = TlSolver::Solve(input, control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(result));
    EXPECT_EQ(std::get<SolverFailure>(result).code, SolverFailureCode::kCanceled);
    const auto finishedCalls = calls.load();
    EXPECT_NO_THROW(SolveTask(input));
    EXPECT_EQ(calls.load(), finishedCalls);
}
TEST(TlSolverTest, PchipHandlesTwoThreeFourAndLongProfilesWithRepeatableOwnedFields)
{
    const auto reference = ReadReference("Incoherent");
    for (const std::size_t count : {2U, 3U, 4U, 7U}) {
        auto input = test_support::InputFromReference(reference.at("input"));
        input.solver.soundSpeedInterpolation = SoundSpeedInterpolation::kPchip;
        auto& sound = input.medium.soundSpeed;
        sound.depthM.resize(count);
        sound.speedMps.assign(count, 1500.0);
        for (std::size_t index = 0; index < count; ++index) {
            sound.depthM[index] = 1000.0 * static_cast<double>(index) / static_cast<double>(count - 1);
        }
        const auto first = SolveTask(input);
        const auto second = SolveTask(input);
        EXPECT_EQ(first.tlDb, second.tlDb) << "剖面点数：" << count;
        EXPECT_TRUE(std::all_of(first.tlDb.begin(), first.tlDb.end(), [](double value) { return std::isfinite(value); })
        );
        EXPECT_EQ(first.rangeM, second.rangeM);
        EXPECT_EQ(first.depthM, second.depthM);
        EXPECT_DOUBLE_EQ(first.minTlDb, second.minTlDb);
        EXPECT_DOUBLE_EQ(first.displayMinTlDb, second.displayMinTlDb);
        EXPECT_EQ(first.effectiveParameters.soundSpeedInterpolation, SoundSpeedInterpolation::kPchip);
    }
}
TEST(TlSolverTest, NonuniformPchipProfilesRemainRepeatableAcrossConcurrentCalls)
{
    auto input = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    input.solver.soundSpeedInterpolation = SoundSpeedInterpolation::kPchip;
    input.medium.soundSpeed = {{}, {0.0, 70.0, 260.0, 540.0, 1000.0}, {1490.0, 1502.0, 1488.0, 1495.0, 1510.0}};
    SolverControl control;
    control.maxThreads = 4;
    const auto reference = SolveTask(input, control);
    auto first = std::async(std::launch::async, [&] { return SolveTask(input, control); });
    auto second = std::async(std::launch::async, [&] { return SolveTask(input, control); });
    for (const auto& result : {first.get(), second.get()}) {
        EXPECT_EQ(result.tlDb, reference.tlDb);
        EXPECT_DOUBLE_EQ(result.minTlDb, reference.minTlDb);
        EXPECT_DOUBLE_EQ(result.displayMinTlDb, reference.displayMinTlDb);
        EXPECT_TRUE(std::all_of(result.tlDb.begin(), result.tlDb.end(), [](double value) {
            return std::isfinite(value);
        }));
    }
}
std::size_t MinimumBudget(const std::function<bool(std::size_t)>& accepted)
{
    std::size_t lower = 1;
    std::size_t upper = 1024 * 1024;
    if (!accepted(upper)) {
        throw std::runtime_error("测试输入在充足预算下未完成求解");
    }
    while (lower < upper) {
        const auto middle = lower + (upper - lower) / 2;
        if (accepted(middle)) {
            upper = middle;
        } else {
            lower = middle + 1;
        }
    }
    return lower;
}
SectionInput BudgetInput(const nlohmann::json& reference, SoundSpeedInterpolation interpolation, bool array)
{
    auto input = test_support::InputFromReference(reference.at("input"));
    input.grid.rangeCount = 5;
    input.grid.depthCount = 5;
    input.solver.rayCount = 8;
    input.solver.soundSpeedInterpolation = interpolation;
    if (interpolation == SoundSpeedInterpolation::kQuadratic) {
        input.medium.soundSpeed = {{-1000.0, 7000.0}, {0.0, 1000.0}, {1500.0, 1500.0, 1500.0, 1500.0}};
    }
    if (array) {
        input.solver.fieldMode = FieldMode::kCoherent;
        input.solver.verticalArray.enabled = true;
        input.solver.verticalArray.elementCount = 2;
        input.solver.verticalArray.elementDepthsM = {450.0, 550.0};
    }
    return input;
}
TEST(TlSolverTest, BudgetBoundariesSeparateInputAndWorkWithoutExposingStorageFormula)
{
    const auto reference = ReadReference("Incoherent");
    for (const auto interpolation :
         {SoundSpeedInterpolation::kLinear, SoundSpeedInterpolation::kN2Linear, SoundSpeedInterpolation::kPchip,
          SoundSpeedInterpolation::kCubic, SoundSpeedInterpolation::kQuadratic}) {
        for (const bool array : {false, true}) {
            for (const std::size_t threads : {1U, 8U}) {
                SCOPED_TRACE(
                    ::testing::Message() << "插值=" << static_cast<int>(interpolation) << " 阵列=" << array
                                         << " 线程=" << threads
                );
                const auto solve = [&](std::size_t budget) {
                    SolverControl control;
                    control.maxThreads = threads;
                    control.maxWorkBytes = budget;
                    return TlSolver::Solve(BudgetInput(reference, interpolation, array), control);
                };
                const auto successful = MinimumBudget([&](std::size_t budget) {
                    const auto output = solve(budget);
                    if (const auto* failure = std::get_if<SolverFailure>(&output)) {
                        EXPECT_TRUE(
                            failure->code == SolverFailureCode::kInputCapacityExceeded ||
                            failure->code == SolverFailureCode::kWorkCapacityExceeded
                        );
                        return false;
                    }
                    return true;
                });
                const auto below = solve(successful - 1);
                ASSERT_TRUE(std::holds_alternative<SolverFailure>(below));
                EXPECT_EQ(std::get<SolverFailure>(below).code, SolverFailureCode::kWorkCapacityExceeded);
                const auto inputAccepted = MinimumBudget([&](std::size_t budget) {
                    const auto output = solve(budget);
                    if (const auto* failure = std::get_if<SolverFailure>(&output)) {
                        return failure->code != SolverFailureCode::kInputCapacityExceeded;
                    }
                    return true;
                });
                ASSERT_LT(inputAccepted, successful);
                const auto beforeInput = solve(inputAccepted - 1);
                ASSERT_TRUE(std::holds_alternative<SolverFailure>(beforeInput));
                EXPECT_EQ(std::get<SolverFailure>(beforeInput).code, SolverFailureCode::kInputCapacityExceeded);
                EXPECT_EQ(std::get<SolverFailure>(solve(inputAccepted)).code, SolverFailureCode::kWorkCapacityExceeded);
                const auto exact = solve(successful);
                const auto abundant = solve(1024 * 1024);
                ASSERT_TRUE(std::holds_alternative<SectionField>(exact));
                ASSERT_TRUE(std::holds_alternative<SectionField>(abundant));
                const auto& actual = std::get<SectionField>(exact);
                const auto& expected = std::get<SectionField>(abundant);
                EXPECT_EQ(actual.tlDb, expected.tlDb);
                EXPECT_EQ(actual.rangeM, expected.rangeM);
                EXPECT_EQ(actual.depthM, expected.depthM);
                EXPECT_DOUBLE_EQ(actual.minTlDb, expected.minTlDb);
                EXPECT_DOUBLE_EQ(actual.displayMinTlDb, expected.displayMinTlDb);
            }
        }
    }
}
TEST(TlSolverTest, TinyGridBudgetIncludesConcurrentThreadStartupAndReleasesAllStorage)
{
    const auto reference = ReadReference("Incoherent");
    for (const bool array : {false, true}) {
        for (const std::size_t depths : {1U, 2U}) {
            auto input = BudgetInput(reference, SoundSpeedInterpolation::kLinear, array);
            input.grid.rangeCount = 1;
            input.grid.depthCount = depths;
            SolverControl control;
            control.maxThreads = 8;
            const auto minimum = MinimumBudget([&](std::size_t budget) {
                control.maxWorkBytes = budget;
                return std::holds_alternative<SectionField>(TlSolver::Solve(input, control));
            });
            control.maxWorkBytes = minimum - 1;
            const auto below = TlSolver::Solve(input, control);
            ASSERT_TRUE(std::holds_alternative<SolverFailure>(below));
            EXPECT_EQ(std::get<SolverFailure>(below).code, SolverFailureCode::kWorkCapacityExceeded);

            std::atomic<std::size_t> calls{0};
            std::atomic<std::size_t> arrived{0};
            std::atomic<bool> released{false};
            std::atomic<bool> timedOut{false};
            test_support::AllocationStats startup;
            test_support::AllocationStats finished;
            test_support::AllocationScope* allocationScope = nullptr;
            control.maxWorkBytes = minimum;
            control.shouldStop = [&] {
                const auto call = calls.fetch_add(1);
                if (call == 0 || call > control.maxThreads) {
                    return false;
                }
                if (arrived.fetch_add(1) + 1 == control.maxThreads) {
                    // 调用线程与七个工作线程均已进入回调，七份启动 payload 仍同时存活。
                    startup = allocationScope->Stats();
                    released.store(true);
                } else {
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (!released.load() && std::chrono::steady_clock::now() < deadline) {
                        std::this_thread::yield();
                    }
                    if (!released.load()) {
                        timedOut.store(true);
                        released.store(true);
                    }
                }
                return timedOut.load();
            };
            bool successful = false;
            {
                test_support::AllocationScope scope;
                allocationScope = &scope;
                {
                    auto owned = input;
                    const auto result = TlSolver::Solve(std::move(owned), control);
                    successful = std::holds_alternative<SectionField>(result);
                }
                finished = scope.Stats();
            }
            const auto key =
                std::string("startup_array_") + std::to_string(array) + "_depths_" + std::to_string(depths);
            RecordProperty(key + "_budget", std::to_string(minimum));
            RecordProperty(key + "_live_bytes", std::to_string(startup.currentBytes));
            RecordProperty(key + "_peak_bytes", std::to_string(finished.peakBytes));
            SCOPED_TRACE(::testing::Message() << "阵列=" << array << " 网格=1x" << depths << " 预算=" << minimum);
            EXPECT_TRUE(successful);
            EXPECT_FALSE(timedOut.load());
            EXPECT_EQ(arrived.load(), control.maxThreads);
            ASSERT_TRUE(startup.complete);
            ASSERT_TRUE(finished.complete);
            EXPECT_GT(startup.currentAllocations, 0U);
            // 本检查覆盖拥有的输入及堆 payload；私有 owner 的栈占用另由实现诊断与预算核对。
            EXPECT_LE(finished.peakBytes, minimum);
            EXPECT_EQ(finished.currentBytes, 0U);
            EXPECT_EQ(finished.currentAllocations, 0U);
        }
    }
}
TEST(TlSolverTest, MovedInputCapacityCountsAndInvalidPhysicsPrecedesBudget)
{
    const auto reference = ReadReference("Incoherent");
    const auto factory = [&] {
        auto input = BudgetInput(reference, SoundSpeedInterpolation::kLinear, false);
        input.medium.soundSpeed.speedMps.reserve(100000);
        return input;
    };
    SolverControl control;
    control.maxWorkBytes = 100000;
    const auto oversized = TlSolver::Solve(factory(), control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(oversized));
    EXPECT_EQ(std::get<SolverFailure>(oversized).code, SolverFailureCode::kInputCapacityExceeded);
    auto invalid = factory();
    invalid.sourceDepthM = 2000.0;
    EXPECT_EQ(
        std::get<SolverFailure>(TlSolver::Solve(std::move(invalid), control)).code, SolverFailureCode::kInvalidInput
    );
    control.maxWorkBytes = 1024 * 1024;
    EXPECT_TRUE(std::holds_alternative<SectionField>(TlSolver::Solve(factory(), control)));
}
TEST(TlSolverTest, MeasuredAllocationPeakFitsTheAcceptedBudgetAndAllStorageIsReleased)
{
    const auto reference = ReadReference("Incoherent");
    for (const auto interpolation :
         {SoundSpeedInterpolation::kLinear, SoundSpeedInterpolation::kN2Linear, SoundSpeedInterpolation::kPchip,
          SoundSpeedInterpolation::kCubic, SoundSpeedInterpolation::kQuadratic}) {
        for (const bool array : {false, true}) {
            for (const std::size_t threads : {1U, 8U}) {
                SolverControl control;
                control.maxThreads = threads;
                const auto minimum = MinimumBudget([&](std::size_t budget) {
                    control.maxWorkBytes = budget;
                    return std::holds_alternative<SectionField>(
                        TlSolver::Solve(BudgetInput(reference, interpolation, array), control)
                    );
                });
                control.maxWorkBytes = minimum;
                test_support::AllocationStats stats;
                bool successful = false;
                {
                    test_support::AllocationScope scope;
                    {
                        auto input = BudgetInput(reference, interpolation, array);
                        auto output = TlSolver::Solve(std::move(input), control);
                        successful = std::holds_alternative<SectionField>(output);
                    }
                    stats = scope.Stats();
                }
                SCOPED_TRACE(
                    ::testing::Message() << "插值=" << static_cast<int>(interpolation) << " 阵列=" << array
                                         << " 线程=" << threads << " 预算=" << minimum
                );
                ASSERT_TRUE(stats.complete);
                EXPECT_TRUE(successful);
                EXPECT_GT(stats.cAllocationCount, 0U);
                EXPECT_GT(stats.cppAllocationCount, 0U);
                EXPECT_LE(stats.peakBytes, minimum);
                EXPECT_EQ(stats.currentBytes, 0U);
                EXPECT_EQ(stats.currentAllocations, 0U);
            }
        }
    }
}
TEST(TlSolverTest, ReportsNumericalFailureInsteadOfFabricating120DbForSubnormalRange)
{
    auto input = test_support::InputFromReference(ReadReference("Incoherent").at("input"));
    input.grid = {0.0, 1e-310, 2, 0.0, 1000.0, 11};
    input.solver.rayCount = 2;
    const auto outcome = TlSolver::Solve(std::move(input));
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(outcome));
    EXPECT_EQ(std::get<SolverFailure>(outcome).code, SolverFailureCode::kNumericalError);
}
TEST(TlSolverTest, ColocatedCoherentElementsMatchIndependentAmplitudeSuperposition)
{
    auto input = test_support::InputFromReference(ReadReference("Coherent").at("input"));
    input.solver.rayCount = 64;
    const auto single = SolveTask(input);
    input.solver.verticalArray.enabled = true;
    input.solver.verticalArray.elementDepthsM = {input.sourceDepthM, input.sourceDepthM};
    // 同相同址阵元：振幅相加。功率归一化时增益 sqrt(2)，否则增益 2。
    for (const bool normalize : {false, true}) {
        input.solver.verticalArray.normalizePower = normalize;
        const auto array = SolveTask(input);
        const double gainDb = (normalize ? 10.0 : 20.0) * std::log10(2.0);
        std::size_t compared = 0;
        for (std::size_t index = 0; index < single.tlDb.size(); ++index) {
            if (single.tlDb[index] < 150.0) {
                EXPECT_NEAR(array.tlDb[index], single.tlDb[index] - gainDb, 0.0001);
                ++compared;
            }
        }
        EXPECT_GT(compared, 0U);
    }
}
TEST(TlSolverTest, ConstantMediumRemainsInvariantAcrossInterpolationAndThreadCounts)
{
    auto input = test_support::InputFromReference(ReadReference("Coherent").at("input"));
    input.solver.rayCount = 64;
    input.medium.soundSpeed = {{}, {0.0, 250.0, 500.0, 1000.0}, {1500.0, 1500.0, 1500.0, 1500.0}};
    const auto expected = SolveTask(input);
    for (const auto interpolation :
         {SoundSpeedInterpolation::kLinear, SoundSpeedInterpolation::kN2Linear, SoundSpeedInterpolation::kPchip,
          SoundSpeedInterpolation::kCubic, SoundSpeedInterpolation::kQuadratic}) {
        input.solver.soundSpeedInterpolation = interpolation;
        if (interpolation == SoundSpeedInterpolation::kQuadratic) {
            input.medium.soundSpeed.rangeM = {0.0, 7000.0};
            input.medium.soundSpeed.speedMps.assign(8, 1500.0);
        }
        for (const std::size_t threads : {1U, 2U, 4U, 8U}) {
            SolverControl control;
            control.maxThreads = threads;
            const auto result = SolveTask(input, control);
            ASSERT_EQ(result.tlDb.size(), expected.tlDb.size());
            for (std::size_t index = 0; index < expected.tlDb.size(); ++index) {
                EXPECT_NEAR(result.tlDb[index], expected.tlDb[index], 0.0001)
                    << "插值=" << static_cast<int>(interpolation) << " 线程=" << threads;
            }
        }
    }
}
}  // namespace
