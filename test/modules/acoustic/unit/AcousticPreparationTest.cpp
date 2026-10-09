#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/CalculationPlan.h"
#include "acoustic/InputContract.h"
#include "acoustic/Preparation/AcousticEnvironmentPreparer.h"
#include "acoustic/Preparation/SoundSpeedAssimilation.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace {
using namespace dcp::acoustic;

struct PreparationCase
{
    CalculationParameters calculation;
    EnvironmentOptions environment;
};

std::variant<PreparedSection, PreparationFailure> Prepare(
    dcp::environment::EnvironmentReader& reader, const PreparationCase& request, std::size_t index = 0
)
{
    auto planned = PlanCalculation(request.calculation);
    if (const auto* failure = std::get_if<InputFailure>(&planned)) {
        return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
    }
    const auto& plan = std::get<CalculationPlan>(planned);
    auto created = AcousticEnvironmentPreparer::Create(reader, request.environment, plan);
    if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
        return *failure;
    }
    return std::get<AcousticEnvironmentPreparer>(created).Prepare(request.calculation.bearingsDeg.at(index));
}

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
    PreparationCase request;
    request.calculation.longitudeDeg = 150.0;
    request.calculation.latitudeDeg = 30.0;
    request.calculation.bearingsDeg = {90.0};
    request.calculation.maxRangeM = 5000.0;
    request.calculation.frequencyHz = 500.0;
    request.calculation.sources = SingleSource{100.0};
    request.calculation.rangeStepM = 500.0;
    request.calculation.depthStepM = 200.0;
    request.calculation.solver.rayCount = 31;
    request.environment = options;
    auto outcome = Prepare(reader, request, 0);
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
    EXPECT_EQ(prepared.effective.boxRangeM, 6000.0);
    request.calculation.sources = SingleSource{99999.0};
    const auto belowBottom = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(belowBottom));
    EXPECT_EQ(std::get<PreparationFailure>(belowBottom).code, PreparationCode::kInvalidInput);
    request.calculation.sources = SingleSource{100.0};
    request.environment.bottomRangeM = {1.0};
    const auto unmatchedBottom = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(unmatchedBottom));
    EXPECT_EQ(std::get<PreparationFailure>(unmatchedBottom).code, PreparationCode::kInvalidInput);
    EXPECT_EQ(std::get<PreparationFailure>(unmatchedBottom).message, "底质剖面必须与实际地形采样轴一一对应");
    request.environment.bottomRangeM.clear();
    request.environment.bottomMaterials.clear();
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(Prepare(reader, request, 0)));
}

TEST(AcousticPreparationTest, EstimatesPhysicalBytesAndCachesContractWithoutNormalizingSentParameters)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto options = environment.Options();
    CalculationParameters parameters;
    parameters.longitudeDeg = 150.0;
    parameters.latitudeDeg = 30.0;
    parameters.frequencyHz = 500.0;
    parameters.sources = SingleSource{100.0};
    parameters.bearingsDeg = {90.0};
    parameters.maxRangeM = 5000.0;
    parameters.rangeStepM = 500.0;
    parameters.depthStepM = 200.0;
    parameters.solver.boxRangeM = 6000.000123;
    // 未选用的观测无效仍按单源合同忽略，并明确告警。
    options.observation = SoundSpeedObservation{};
    const auto plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    dcp::environment::EnvironmentReader reader;
    auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
    ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(created));
    auto& preparer = std::get<AcousticEnvironmentPreparer>(created);
    EXPECT_EQ(preparer.EstimateResultBytes(), 8U * (11U * 34U + 11U + 34U));
    auto outcome = preparer.Prepare(90.0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    const auto& prepared = std::get<PreparedSection>(outcome);
    EXPECT_EQ(prepared.input.solver.boxRangeM, parameters.solver.boxRangeM);
    EXPECT_EQ(prepared.input.solver.stepM, 0.0);
    EXPECT_EQ(prepared.input.solver.soundSpeedInterpolation, SoundSpeedInterpolation::kLinear);
    auto effective = prepared.input.solver;
    prepared.effective.ApplyTo(effective);
    EXPECT_NE(effective.boxRangeM, parameters.solver.boxRangeM);
    EXPECT_GT(effective.stepM, 0.0);
    EXPECT_EQ(effective.soundSpeedInterpolation, SoundSpeedInterpolation::kQuadratic);
    EXPECT_NE(
        std::find(prepared.preparation.warnings.begin(), prepared.preparation.warnings.end(), "单源模式未应用观测修正"),
        prepared.preparation.warnings.end()
    );
}

TEST(AcousticPreparationTest, RejectsOversizedBottomBeforeReadingEnvironmentFiles)
{
    dcp::environment::EnvironmentReader reader;
    EnvironmentOptions options;
    options.bottomMaterials.assign(65537, BottomMaterial{1650.0, 0.5, 0.0, 0.0, 1.8});
    PreparationCase request;
    request.environment = options;
    request.calculation.bearingsDeg = {90.0};
    request.calculation.frequencyHz = 500.0;
    request.calculation.sources = SingleSource{100.0};
    request.calculation.maxRangeM = 1000.0;
    request.calculation.rangeStepM = 100.0;
    request.calculation.depthStepM = 100.0;
    const auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(outcome));
    EXPECT_EQ(std::get<PreparationFailure>(outcome).code, PreparationCode::kInvalidInput);
}
TEST(AcousticPreparationTest, OwnsFrozenIdentityAcrossBearingsAndKeepsInitialEstimates)
{
    CalculationParameters parameters;
    parameters.longitudeDeg = 150.0;
    parameters.latitudeDeg = 30.0;
    parameters.frequencyHz = 500.0;
    parameters.sources = SingleSource{100.0};
    parameters.bearingsDeg = {90.0, 0.0};
    parameters.maxRangeM = 5000.0;
    parameters.rangeStepM = 500.0;
    parameters.depthStepM = 200.0;
    const auto plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    for (const bool changeSoundSpeed : {true, false}) {
        SCOPED_TRACE(changeSoundSpeed ? "声速文件" : "地形文件");
        dcp::test::AcousticEnvironmentFixture fixture;
        const auto options = fixture.Options();
        dcp::environment::EnvironmentReader reader;
        auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
        ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(created));
        auto& preparer = std::get<AcousticEnvironmentPreparer>(created);
        const auto resultBytes = preparer.EstimateResultBytes();
        const auto environmentBytes = preparer.EstimateEnvironmentBytes();
        EXPECT_GT(resultBytes, 0U);
        EXPECT_GT(environmentBytes, 0U);
        EXPECT_FALSE(preparer.VerifyData());
        ASSERT_TRUE(std::holds_alternative<PreparedSection>(preparer.Prepare(90.0)));

        const auto& selection = changeSoundSpeed ? options.soundSpeed : options.bathymetry;
        const auto layout = changeSoundSpeed ? dcp::environment::DatasetLayout::kDirectSoundSpeed
                                             : dcp::environment::DatasetLayout::kGebco;
        const auto spec = std::get<dcp::environment::DatasetSpec>(dcp::environment::MakeDatasetSpec(layout, selection));
        const auto path = std::filesystem::path(selection.path);
        std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(1));
        // 文件仍是有效数据，但同一准备对象不能切换到新身份；调用者无需自行拼接冻结与准备顺序。
        EXPECT_TRUE(std::holds_alternative<dcp::environment::DatasetInfo>(reader.Inspect(spec)));
        const auto nextBearing = preparer.Prepare(0.0);
        ASSERT_TRUE(std::holds_alternative<PreparationFailure>(nextBearing));
        EXPECT_EQ(std::get<PreparationFailure>(nextBearing).code, PreparationCode::kDataError);
        const auto failure = preparer.VerifyData();
        ASSERT_TRUE(failure);
        if (failure) {
            EXPECT_EQ(failure->code, PreparationCode::kDataError);
        }
        EXPECT_EQ(preparer.EstimateResultBytes(), resultBytes);
        EXPECT_EQ(preparer.EstimateEnvironmentBytes(), environmentBytes);
    }
}
TEST(AcousticPreparationTest, CreationRejectsUnreadableDataAndUnboundedResultGrid)
{
    dcp::test::AcousticEnvironmentFixture fixture;
    auto options = fixture.Options();
    CalculationParameters parameters;
    parameters.longitudeDeg = 150.0;
    parameters.latitudeDeg = 30.0;
    parameters.frequencyHz = 500.0;
    parameters.sources = SingleSource{100.0};
    parameters.bearingsDeg = {90.0};
    parameters.maxRangeM = 5000.0;
    parameters.rangeStepM = 1e-9;
    parameters.depthStepM = 200.0;
    auto plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    dcp::environment::EnvironmentReader reader;
    auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(created));
    EXPECT_EQ(std::get<PreparationFailure>(created).code, PreparationCode::kCapacity);

    parameters.rangeStepM = 500.0;
    plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    options.soundSpeed.path += ".missing";
    const auto missingData = AcousticEnvironmentPreparer::Create(reader, options, plan);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(missingData));
    EXPECT_EQ(std::get<PreparationFailure>(missingData).code, PreparationCode::kDataError);
}
TEST(AcousticPreparationTest, AppliesObservationBeforeGuardColumnAndForcesArrayCoherence)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto options = environment.Options();
    dcp::environment::EnvironmentReader reader;
    SolverParameters solver;
    solver.verticalArray.enabled = true;
    solver.verticalArray.elementCount = 5;
    options.observation = SoundSpeedObservation{{0.0, 100.0, 200.0}, {1500.0, 1501.0, 1502.0}, 3000.0, 0.7};
    PreparationCase request;
    request.calculation.longitudeDeg = 150.0;
    request.calculation.latitudeDeg = 30.0;
    request.calculation.bearingsDeg = {90.0};
    request.calculation.maxRangeM = 5000.0;
    request.calculation.frequencyHz = 500.0;
    request.calculation.sources = ActSources{100.0, 150.0};
    request.calculation.rangeStepM = 500.0;
    request.calculation.depthStepM = 200.0;
    request.calculation.solver = solver;
    request.environment = options;
    const auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    const auto& prepared = std::get<PreparedSection>(outcome);
    EXPECT_EQ(prepared.input.solver.fieldMode, FieldMode::kIncoherent);
    auto effective = prepared.input.solver;
    prepared.effective.ApplyTo(effective);
    EXPECT_EQ(effective.fieldMode, FieldMode::kCoherent);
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
        dcp::environment::DatasetSelection options;
        const auto filename = sample.at("file").get<std::string>();
        options.path = (std::filesystem::path(DCP_ENVIRONMENT_DATA_DIRECTORY) / filename).string();
        options.datasetId = filename;
        const auto layout = filename == "sp_1.nc" ? dcp::environment::DatasetLayout::kDirectSoundSpeed
                                                  : dcp::environment::DatasetLayout::kGebco;
        if (!std::filesystem::exists(options.path)) {
            GTEST_SKIP() << "大型环境数据未配置";
        }
        const auto spec = dcp::environment::MakeDatasetSpec(layout, options);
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
        // 冻结旧索引和标注前缀；旧点数截短时追加覆盖点，不重录历史夹具。
        const auto ranges = expected.at("rangeM").get<std::vector<double>>();
        const auto latitudes = expected.at("latitudeIndices").get<std::vector<std::size_t>>();
        const auto longitudes = expected.at("longitudeIndices").get<std::vector<std::size_t>>();
        ASSERT_GE(actual.rangeM.size(), ranges.size());
        EXPECT_TRUE(std::equal(ranges.begin(), ranges.end(), actual.rangeM.begin()));
        EXPECT_TRUE(std::equal(latitudes.begin(), latitudes.end(), actual.latitudeIndices.begin()));
        EXPECT_TRUE(std::equal(longitudes.begin(), longitudes.end(), actual.longitudeIndices.begin()));
        EXPECT_GE(actual.rangeM.back(), sample.at("maxRangeM").get<double>());
    }
}

}  // namespace
