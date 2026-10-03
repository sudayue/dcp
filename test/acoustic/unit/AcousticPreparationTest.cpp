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

#include "Preparation/AcousticEnvironmentPreparer.h"
#include "Preparation/SoundSpeedAssimilation.h"
#include "Protocol/Acoustic/SectionCodec.h"
#include "TaskPlanner.h"
#include "acoustic/InputContract.h"
#include "acoustic/TlSolver.h"
#include "support/EnvironmentFixture.h"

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

TEST(AcousticPreparationTest, PreparesSyntheticAxesAndRejectsMissingBottomOrInvalidSource)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto options = environment.Options();
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    TlRequest request;
    request.longitudeDeg = 150.0;
    request.latitudeDeg = 30.0;
    request.bearingsDeg = {90.0};
    request.maxRangeM = 5000.0;
    request.frequencyHz = 500.0;
    request.sourceDepthM = 100.0;
    request.rangeStepM = 500.0;
    request.depthStepM = 200.0;
    request.solver.rayCount = 31;
    request.environment = options;
    auto outcome = preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request)));
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome))
        << (std::get_if<PreparationFailure>(&outcome) ? std::get<PreparationFailure>(outcome).message : "");
    auto prepared = std::get<PreparedSection>(std::move(outcome));
    EXPECT_EQ(prepared.input.grid.rangeCount, 11U);
    EXPECT_DOUBLE_EQ(prepared.input.grid.endRangeM, 5000.0);
    EXPECT_DOUBLE_EQ(prepared.input.solver.boxRangeM, 6000.0);
    EXPECT_EQ(prepared.input.medium.soundSpeed.depthM.size(), 5U);
    EXPECT_DOUBLE_EQ(prepared.input.medium.soundSpeed.rangeM.front(), -20000000.0);
    EXPECT_DOUBLE_EQ(prepared.input.medium.soundSpeed.rangeM[1], 0.0);
    EXPECT_GE(prepared.input.medium.bathymetry.rangeM.size(), 2U);
    EXPECT_EQ(prepared.input.medium.bottomRangeM, prepared.input.medium.bathymetry.rangeM);
    EXPECT_EQ(prepared.input.medium.bottomMaterials.size(), prepared.input.medium.bottomRangeM.size());
    EXPECT_EQ(prepared.preparation.provenance.size(), 3U);
    EXPECT_TRUE(std::holds_alternative<SectionField>(TlSolver::Solve(std::move(prepared.input))));
    request.sourceDepthM = 99999.0;
    const auto belowBottom = preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request)));
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(belowBottom));
    EXPECT_EQ(std::get<PreparationFailure>(belowBottom).code, PreparationCode::kInvalidInput);
    request.sourceDepthM = 100.0;
    request.environment.bottomMaterials.clear();
    EXPECT_TRUE(
        std::holds_alternative<PreparationFailure>(preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request))))
    );
}

TEST(AcousticPreparationTest, RejectsOversizedBottomBeforeReadingEnvironmentFiles)
{
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    EnvironmentOptions options;
    options.bottomMaterials.assign(65537, BottomMaterial{1650.0, 0.5, 0.0, 0.0, 1.8});
    TlRequest request;
    request.environment = options;
    request.bearingsDeg = {90.0};
    request.frequencyHz = 500.0;
    request.sourceDepthM = 100.0;
    request.maxRangeM = 1000.0;
    request.rangeStepM = 100.0;
    request.depthStepM = 100.0;
    const auto outcome = preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request)));
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(outcome));
    EXPECT_EQ(std::get<PreparationFailure>(outcome).code, PreparationCode::kInvalidInput);
}
TEST(AcousticPreparationTest, AppliesObservationBeforeGuardColumnAndForcesArrayCoherence)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto options = environment.Options();
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    SolverParameters solver;
    solver.verticalArray.enabled = true;
    solver.verticalArray.elementCount = 5;
    options.observation = SoundSpeedObservation{{0.0, 100.0, 200.0}, {1500.0, 1501.0, 1502.0}, 3000.0, 0.7};
    TlRequest request;
    request.longitudeDeg = 150.0;
    request.latitudeDeg = 30.0;
    request.bearingsDeg = {90.0};
    request.maxRangeM = 5000.0;
    request.frequencyHz = 500.0;
    request.mode = CalculationMode::kAct;
    request.transmitDepthM = 100.0;
    request.receiveDepthM = 150.0;
    request.rangeStepM = 500.0;
    request.depthStepM = 200.0;
    request.solver = solver;
    request.environment = options;
    const auto outcome = preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request)));
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    const auto& prepared = std::get<PreparedSection>(outcome);
    EXPECT_EQ(prepared.input.solver.fieldMode, FieldMode::kCoherent);
    auto effective = prepared.input.solver;
    std::get<InputContract>(InputContract::Check(prepared.input)).ApplyTo(effective);
    EXPECT_EQ(effective.soundSpeedInterpolation, SoundSpeedInterpolation::kQuadratic);
    EXPECT_TRUE(prepared.preparation.provenance.front().observationsApplied);
    const auto& sound = prepared.input.medium.soundSpeed;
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
            dcp::environment::SamplingRule::kGlobalFast
        );
        ASSERT_TRUE(std::holds_alternative<dcp::environment::GeographicSamples>(result));
        const auto& actual = std::get<dcp::environment::GeographicSamples>(result);
        const auto& expected = sample.at("expected");
        EXPECT_EQ(actual.rangeM, expected.at("rangeM").get<std::vector<double>>());
        EXPECT_EQ(actual.latitudeIndices, expected.at("latitudeIndices").get<std::vector<std::size_t>>());
        EXPECT_EQ(actual.longitudeIndices, expected.at("longitudeIndices").get<std::vector<std::size_t>>());
    }
}
TEST(AcousticPreparationTest, EncodesBothRolesFromOneOwnedMediumAndRejectsSecondInvalidSource)
{
    dcp::test::AcousticEnvironmentFixture environment;
    dcp::environment::EnvironmentReader reader;
    AcousticEnvironmentPreparer preparer(reader);
    TlRequest request;
    request.longitudeDeg = 150.0;
    request.latitudeDeg = 30.0;
    request.bearingsDeg = {90.0};
    request.frequencyHz = 500.0;
    request.maxRangeM = 5000.0;
    request.rangeStepM = 500.0;
    request.depthStepM = 200.0;
    request.mode = CalculationMode::kAct;
    request.transmitDepthM = 100.0;
    request.receiveDepthM = 150.0;
    request.environment = environment.Options();
    auto outcome = preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request)));
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    auto prepared = std::get<PreparedSection>(std::move(outcome));
    const auto* speeds = prepared.input.medium.soundSpeed.speedMps.data();
    SectionIdentity identity{"calculate", "transmit", 0, SourceRole::kTransmit, 90.0};
    const auto transmit = SectionCodec::EncodeTask(identity, prepared.preparation, prepared.input);
    identity.taskId = "receive";
    identity.sourceRole = SourceRole::kReceive;
    prepared.input.sourceDepthM = request.receiveDepthM;
    const auto receive = SectionCodec::EncodeTask(identity, prepared.preparation, prepared.input);
    EXPECT_EQ(speeds, prepared.input.medium.soundSpeed.speedMps.data());
    ASSERT_TRUE(std::holds_alternative<std::string>(transmit));
    ASSERT_TRUE(std::holds_alternative<std::string>(receive));
    const auto first = std::get<SectionTaskMessage>(SectionCodec::DecodeTask(std::get<std::string>(transmit)));
    const auto second = std::get<SectionTaskMessage>(SectionCodec::DecodeTask(std::get<std::string>(receive)));
    EXPECT_EQ(first.input.medium.soundSpeed.speedMps, second.input.medium.soundSpeed.speedMps);
    EXPECT_DOUBLE_EQ(first.input.sourceDepthM, 100.0);
    EXPECT_DOUBLE_EQ(second.input.sourceDepthM, 150.0);
    request.receiveDepthM = 99999.0;
    EXPECT_TRUE(
        std::holds_alternative<PreparationFailure>(preparer.Prepare(request, 0, std::get<TaskPlan>(PlanTasks(request))))
    );
    EXPECT_TRUE(
        std::holds_alternative<PreparationFailure>(preparer.Prepare(request, 1, std::get<TaskPlan>(PlanTasks(request))))
    );
}
}  // namespace
