#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/Preparation/AcousticEnvironmentPreparer.h"
#include "acoustic/Preparation/SoundSpeedAssimilation.h"
#include "acoustic/Solver/FastAcousticInput.h"

namespace {
using namespace dcp::acoustic;

TEST(AcousticPreparationTest, ObservationMatchesExtractedOriginalKernelAtEveryDepthAndRange)
{
    std::ifstream input(std::filesystem::path(DCP_ACOUSTIC_FIXTURE_DIRECTORY) / "ObservationExpected.json");
    ASSERT_TRUE(input.good());
    const auto fixture = nlohmann::json::parse(input);
    dcp::environment::SoundSpeedSection section;
    section.depthM = fixture.at("depthM").get<std::vector<double>>();
    section.rangeM = fixture.at("rangeM").get<std::vector<double>>();
    const auto history = fixture.at("historyMps").get<std::vector<double>>();
    for (double speed : history) {
        section.speedMps.insert(section.speedMps.end(), section.rangeM.size(), speed);
    }
    SoundSpeedObservation observation;
    observation.depthM = fixture.at("observationDepthM").get<std::vector<double>>();
    observation.speedMps = fixture.at("observationMps").get<std::vector<double>>();
    observation.rangeScaleM = fixture.at("rangeScaleM").get<double>();
    observation.beta = fixture.at("beta").get<double>();
    const auto failure = ApplySoundSpeedObservation(section, observation);
    ASSERT_FALSE(failure.has_value());
    EXPECT_EQ(section.speedMps, fixture.at("expectedDepthMajor").get<std::vector<double>>());
    const auto unchanged = section.speedMps;
    observation.rangeScaleM = 0.0;
    EXPECT_TRUE(ApplySoundSpeedObservation(section, observation).has_value());
    EXPECT_EQ(section.speedMps, unchanged);
    observation.rangeScaleM = 3000.0;
    observation.depthM[1] = observation.depthM[0];
    EXPECT_TRUE(ApplySoundSpeedObservation(section, observation).has_value());
}

EnvironmentOptions RealEnvironment()
{
    const std::filesystem::path root(DCP_ENVIRONMENT_DATA_DIRECTORY);
    EnvironmentOptions options;
    options.soundSpeed.path = (root / "sp_1.nc").string();
    options.soundSpeed.datasetId = "direct-sp-1";
    options.bathymetry.path = (root / "GEBCO_2026.nc").string();
    options.bathymetry.datasetId = "gebco-2026";
    options.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}};
    return options;
}

TEST(AcousticPreparationTest, PreparesIndependentRealAxesAndRejectsMissingBottomOrInvalidSource)
{
    auto options = RealEnvironment();
    if (!std::filesystem::exists(options.soundSpeed.path) || !std::filesystem::exists(options.bathymetry.path)) {
        GTEST_SKIP() << "大型环境数据未配置";
    }
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    const dcp::environment::GeographicSection section{150.0, 30.0, 90.0, 5000.0};
    SolverParameters solver;
    solver.rayCount = 31;
    auto outcome = preparer.Prepare(section, options, 500.0, 200.0, solver, {100.0});
    ASSERT_TRUE(std::holds_alternative<PreparedEnvironment>(outcome))
        << (std::get_if<PreparationFailure>(&outcome) ? std::get<PreparationFailure>(outcome).message : "");
    auto prepared = std::get<PreparedEnvironment>(std::move(outcome));
    EXPECT_EQ(prepared.grid.rangeCount, 11U);
    EXPECT_DOUBLE_EQ(prepared.grid.endRangeM, 5000.0);
    EXPECT_DOUBLE_EQ(prepared.solver.boxRangeM, 6000.0);
    EXPECT_EQ(prepared.environment.soundSpeed.depthM.size(), 78U);
    EXPECT_DOUBLE_EQ(prepared.environment.soundSpeed.rangeM.front(), -20000000.0);
    EXPECT_DOUBLE_EQ(prepared.environment.soundSpeed.rangeM[1], 0.0);
    EXPECT_GT(prepared.environment.bathymetry.rangeM.size(), prepared.environment.soundSpeed.rangeM.size());
    EXPECT_EQ(prepared.environment.bottomRangeM, prepared.environment.bathymetry.rangeM);
    EXPECT_EQ(prepared.environment.bottomMaterials.size(), prepared.environment.bottomRangeM.size());
    EXPECT_EQ(prepared.environment.provenance.size(), 3U);
    SectionTask task;
    task.calculationId = "prepare-calculation";
    task.taskId = "prepare-task";
    task.bearingDeg = 90.0;
    task.frequencyHz = 500.0;
    task.sourceDepthM = 100.0;
    task.grid = prepared.grid;
    task.solver = prepared.solver;
    task.environment = std::move(prepared.environment);
    EXPECT_TRUE(std::holds_alternative<FastAcousticInput>(FastAcousticInput::Prepare(std::move(task))));
    const auto belowBottom = preparer.Prepare(section, options, 500.0, 200.0, solver, {99999.0});
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(belowBottom));
    EXPECT_EQ(std::get<PreparationFailure>(belowBottom).code, PreparationCode::kInvalidInput);
    options.bottomMaterials.clear();
    EXPECT_TRUE(
        std::holds_alternative<PreparationFailure>(preparer.Prepare(section, options, 500.0, 200.0, solver, {100.0})));
}

TEST(AcousticPreparationTest, RejectsOversizedBottomBeforeReadingEnvironmentFiles)
{
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    EnvironmentOptions options;
    options.bottomMaterials.assign(65537, BottomMaterial{1650.0, 0.5, 0.0, 0.0, 1.8});
    const auto outcome = preparer.Prepare({150.0, 30.0, 90.0, 5000.0}, options, 500.0, 200.0, {}, {100.0});
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(outcome));
    EXPECT_EQ(std::get<PreparationFailure>(outcome).code, PreparationCode::kInvalidInput);
}
TEST(AcousticPreparationTest, AppliesObservationBeforeGuardColumnAndForcesArrayCoherence)
{
    auto options = RealEnvironment();
    if (!std::filesystem::exists(options.soundSpeed.path) || !std::filesystem::exists(options.bathymetry.path)) {
        GTEST_SKIP() << "大型环境数据未配置";
    }
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    SolverParameters solver;
    solver.verticalArray.enabled = true;
    solver.verticalArray.elementCount = 5;
    options.observation = SoundSpeedObservation{{0.0, 100.0, 200.0}, {1500.0, 1501.0, 1502.0}, 3000.0, 0.7};
    const auto outcome = preparer.Prepare({150.0, 30.0, 90.0, 5000.0}, options, 500.0, 200.0, solver, {100.0, 150.0});
    ASSERT_TRUE(std::holds_alternative<PreparedEnvironment>(outcome));
    const auto& prepared = std::get<PreparedEnvironment>(outcome);
    EXPECT_EQ(prepared.solver.fieldMode, FieldMode::kCoherent);
    EXPECT_EQ(prepared.solver.soundSpeedInterpolation, SoundSpeedInterpolation::kQuadratic);
    EXPECT_TRUE(prepared.environment.provenance.front().observationsApplied);
    const auto& sound = prepared.environment.soundSpeed;
    for (std::size_t depth = 0; depth < sound.depthM.size(); ++depth) {
        EXPECT_DOUBLE_EQ(sound.speedMps[depth * sound.rangeM.size()], sound.speedMps[depth * sound.rangeM.size() + 1]);
    }
}

TEST(AcousticPreparationTest, GeographicSamplesMatchOriginalSourceOnTwoRealIndependentGrids)
{
    std::ifstream input(std::filesystem::path(DCP_ACOUSTIC_FIXTURE_DIRECTORY) / "GlobalSamplingExpected.json");
    ASSERT_TRUE(input.good());
    const auto fixture = nlohmann::json::parse(input);
    dcp::environment::EnvironmentReader reader;
    for (const auto& sample : fixture.at("cases")) {
        DatasetOptions options;
        const auto filename = sample.at("file").get<std::string>();
        options.path = (std::filesystem::path(DCP_ENVIRONMENT_DATA_DIRECTORY) / filename).string();
        options.datasetId = filename;
        options.layout = filename == "sp_1.nc" ? DatasetLayout::kDirectSoundSpeed : DatasetLayout::kGebco;
        if (!std::filesystem::exists(options.path)) {
            GTEST_SKIP() << "大型环境数据未配置";
        }
        const auto spec = dcp::environment::MakeDatasetSpec(options);
        ASSERT_TRUE(std::holds_alternative<dcp::environment::DatasetSpec>(spec));
        const auto info = reader.Inspect(std::get<dcp::environment::DatasetSpec>(spec));
        ASSERT_TRUE(std::holds_alternative<dcp::environment::DatasetInfo>(info));
        const auto result = dcp::environment::SampleSection(
            std::get<dcp::environment::DatasetInfo>(info),
            {sample.at("longitudeDeg"), sample.at("latitudeDeg"), sample.at("bearingDeg"), sample.at("maxRangeM")},
            dcp::environment::SamplingRule::kGlobalFast);
        ASSERT_TRUE(std::holds_alternative<dcp::environment::GeographicSamples>(result));
        const auto& actual = std::get<dcp::environment::GeographicSamples>(result);
        const auto& expected = sample.at("expected");
        EXPECT_EQ(actual.rangeM, expected.at("rangeM").get<std::vector<double>>());
        EXPECT_EQ(actual.latitudeIndices, expected.at("latitudeIndices").get<std::vector<std::size_t>>());
        EXPECT_EQ(actual.longitudeIndices, expected.at("longitudeIndices").get<std::vector<std::size_t>>());
    }
}
}  // namespace
