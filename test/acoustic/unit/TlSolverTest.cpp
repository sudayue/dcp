#include <algorithm>
#include <cmath>
#include <fstream>
#include <future>
#include <limits>
#include <string>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/SectionTestSupport.h"
#include "acoustic/Solver/TlSolver.h"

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

SectionResult SolveTask(const SectionTask& task, const SolverControl& control = {})
{
    auto prepared = FastAcousticInput::Prepare(task);
    if (const auto* failure = std::get_if<SolverFailure>(&prepared)) {
        throw std::runtime_error(failure->message);
    }
    auto output = TlSolver::Solve(std::move(std::get<FastAcousticInput>(prepared)), control);
    if (const auto* failure = std::get_if<SolverFailure>(&output)) {
        throw std::runtime_error(failure->message);
    }
    return std::move(std::get<SectionResult>(output));
}

class TlReferenceTest : public ::testing::TestWithParam<const char*>
{
};

TEST_P(TlReferenceTest, MatchesOriginalSingleThreadCoordinatesAndAllTlValues)
{
    const auto reference = ReadReference(GetParam());
    const auto task = test_support::TaskFromReference(reference.at("input"));
    const auto result = SolveTask(task);
    const auto& expected = reference.at("expected");
    EXPECT_EQ(result.rangeM, expected.at("rangeM").get<std::vector<double>>());
    EXPECT_EQ(result.depthM, expected.at("depthM").get<std::vector<double>>());
    EXPECT_EQ(result.tlDb, expected.at("tlDb").get<std::vector<double>>());
    EXPECT_DOUBLE_EQ(result.minTlDb, expected.at("minTlDb").get<double>());
    EXPECT_DOUBLE_EQ(result.displayMinTlDb, expected.at("displayMinTlDb").get<double>());
    EXPECT_EQ(result.taskId, task.taskId);
}
INSTANTIATE_TEST_SUITE_P(OriginalGlobal, TlReferenceTest,
                         ::testing::Values("Incoherent", "Coherent", "SemiCoherent", "VerticalShort", "VerticalLong",
                                           "LegacyBeamBAngles", "Rays1001", "AbsorptionThorp",
                                           "AbsorptionFrancoisGarrison", "InterpolationCubic", "InterpolationN2",
                                           "SurfaceRigid", "BottomRigid", "BottomVacuum", "BeamGeometricRay",
                                           "BeamGaussianRay", "BeamGaussianSimple", "BeamCervenyCartesian"));

TEST(TlSolverTest, RejectsNonFiniteShapeUncoveredSourceAndOversizedInputBeforeEngine)
{
    const auto base = test_support::TaskFromReference(ReadReference("Incoherent").at("input"));
    auto task = base;
    task.frequencyHz = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(FastAcousticInput::Prepare(task)));
    task = base;
    task.environment.soundSpeed.speedMps.pop_back();
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(FastAcousticInput::Prepare(task)));
    task = base;
    task.sourceDepthM = 1001.0;
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(FastAcousticInput::Prepare(task)));
    task = base;
    task.grid.rangeCount = 10000000;
    EXPECT_TRUE(std::holds_alternative<SolverFailure>(FastAcousticInput::Prepare(task)));
}

TEST(TlSolverTest, ComputesThinAxesWithoutMirrorIndexOverflowAndKeepsActualCoordinates)
{
    auto task = test_support::TaskFromReference(ReadReference("Incoherent").at("input"));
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
    const auto task = test_support::TaskFromReference(ReadReference("VerticalLong").at("input"));
    auto prepared = FastAcousticInput::Prepare(task);
    ASSERT_TRUE(std::holds_alternative<FastAcousticInput>(prepared));
    const auto beforeAllocation = FastAcousticInput::Prepare(task, 1);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(beforeAllocation));
    EXPECT_EQ(std::get<SolverFailure>(beforeAllocation).code, SolverFailureCode::kCapacityExceeded);
    SolverControl control;
    control.maxWorkBytes = 1;
    const auto limited = TlSolver::Solve(std::move(std::get<FastAcousticInput>(prepared)), control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(limited));
    EXPECT_EQ(std::get<SolverFailure>(limited).code, SolverFailureCode::kCapacityExceeded);
    prepared = FastAcousticInput::Prepare(task);
    ASSERT_TRUE(std::holds_alternative<FastAcousticInput>(prepared));
    control = {};
    control.shouldStop = [] { return true; };
    const auto canceled = TlSolver::Solve(std::move(std::get<FastAcousticInput>(prepared)), control);
    ASSERT_TRUE(std::holds_alternative<SolverFailure>(canceled));
    EXPECT_EQ(std::get<SolverFailure>(canceled).code, SolverFailureCode::kCanceled);
    EXPECT_NO_THROW(SolveTask(task));
}

TEST(TlSolverTest, ConcurrentObjectsOwnIndependentEnvironmentAndResults)
{
    const auto task = test_support::TaskFromReference(ReadReference("Coherent").at("input"));
    auto first = std::async(std::launch::async, [&task] { return SolveTask(task); });
    auto second = std::async(std::launch::async, [&task] { return SolveTask(task); });
    const auto a = first.get();
    const auto b = second.get();
    EXPECT_EQ(a.tlDb, b.tlDb);
    EXPECT_NE(a.tlDb.data(), b.tlDb.data());
}

TEST(TlSolverTest, HandlesDeepWaterWith102DynamicLayersAndNonDivisibleActualAxes)
{
    auto task = test_support::TaskFromReference(ReadReference("Incoherent").at("input"));
    task.grid = {0.0, 5432.1, 19, 0.0, 3500.0, 23};
    task.solver.boxRangeM = 6432.1;
    task.solver.boxDepthM = 4000.0;
    task.solver.rayCount = 101;
    task.solver.stepM = 50.0;
    auto& speed = task.environment.soundSpeed;
    speed.rangeM = {-1000.0, 7000.0};
    speed.depthM.clear();
    speed.speedMps.clear();
    for (std::size_t index = 0; index < 102; ++index) {
        speed.depthM.push_back(4000.0 * static_cast<double>(index) / 101.0);
        speed.speedMps.push_back(1500.0);
        speed.speedMps.push_back(1500.0);
    }
    task.environment.bathymetry = {{}, {3500.0}};
    const auto result = SolveTask(task);
    ASSERT_EQ(result.rangeM.size(), 19U);
    ASSERT_EQ(result.depthM.size(), 23U);
    EXPECT_DOUBLE_EQ(result.rangeM.back(), 5432.1);
    EXPECT_DOUBLE_EQ(result.depthM.back(), 3500.0);
    EXPECT_TRUE(std::all_of(result.tlDb.begin(), result.tlDb.end(), [](double value) { return std::isfinite(value); }));
}
TEST(TlSolverTest, HandlesShallowEnvironmentAndBoundedParallelExecution)
{
    auto task = test_support::TaskFromReference(ReadReference("Incoherent").at("input"));
    task.sourceDepthM = 50.0;
    task.grid = {0.0, 1234.5, 13, 0.0, 150.0, 15};
    task.solver.boxRangeM = 2234.5;
    task.solver.boxDepthM = 650.0;
    task.solver.rayCount = 201;
    task.solver.stepM = 15.0;
    task.environment.soundSpeed = {{}, {0.0, 650.0}, {1500.0, 1500.0}};
    task.environment.bathymetry = {{}, {150.0}};
    SolverControl control;
    control.maxThreads = 2;
    const auto result = SolveTask(task, control);
    ASSERT_EQ(result.tlDb.size(), 195U);
    EXPECT_DOUBLE_EQ(result.rangeM.back(), 1234.5);
    EXPECT_DOUBLE_EQ(result.depthM.back(), 150.0);
    EXPECT_TRUE(std::all_of(result.tlDb.begin(), result.tlDb.end(), [](double value) { return std::isfinite(value); }));
}
}  // namespace
