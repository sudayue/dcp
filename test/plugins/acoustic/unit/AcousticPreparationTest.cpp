#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/Acoustic.h"
#include "calculation/AcousticEnvironmentPreparer.h"
#include "calculation/CalculationPlan.h"
#include "plugins/acoustic/NativeEnvironmentFixture.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace {
using namespace dcp::acoustic;
using namespace dcp::acoustic_plugin;

struct PreparationCase
{
    CalculationParameters calculation;
    EnvironmentOptions environment;
};

CalculationParameters NativeParameters()
{
    CalculationParameters parameters;
    parameters.longitude = 120.5;
    parameters.latitude = 20.5;
    parameters.frequency = 1000.0;
    parameters.bearings = {90.0, 0.0, 90.0};
    parameters.sources = ActSources{20.0, 25.0};
    parameters.maxRange = 5000.0;
    parameters.rangeStep = 500.0;
    parameters.depthStep = 200.0;
    parameters.solver.settings.rayCount = 31;
    return parameters;
}

TEST(AcousticPreparationTest, NativeSessionOwnsResourcesBeyondReaderAndUsesFileMaterialsForRepeatedSlots)
{
    dcp::test::NativeAcousticEnvironmentFixture fixture;
    const auto options = fixture.Options();
    const auto planned = PlanCalculation(NativeParameters());
    ASSERT_TRUE(std::holds_alternative<CalculationPlan>(planned));
    const auto& plan = std::get<CalculationPlan>(planned);
    std::optional<AcousticEnvironmentPreparer> preparer;
    {
        dcp::environment::EnvironmentReader reader;
        auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
        ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(created))
            << (std::get_if<PreparationFailure>(&created) ? std::get<PreparationFailure>(created).message : "");
        preparer.emplace(std::get<AcousticEnvironmentPreparer>(std::move(created)));
        EXPECT_GT(preparer->PlanningSize(), 0U);
    }
    auto first = preparer->Prepare(0);
    auto repeated = preparer->Prepare(2);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(first))
        << (std::get_if<PreparationFailure>(&first) ? std::get<PreparationFailure>(first).message : "");
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(repeated));
    const auto& actual = std::get<PreparedSection>(first);
    const auto& again = std::get<PreparedSection>(repeated);
    EXPECT_EQ(actual.input.medium.soundSpeed.speed, again.input.medium.soundSpeed.speed);
    EXPECT_EQ(actual.input.medium.bottomRange, again.input.medium.bottomRange);
    ASSERT_EQ(actual.preparation.provenance.size(), 5U);
    for (const auto& source : actual.preparation.provenance) {
        EXPECT_NE(source.datasetId, "caller.bottom");
    }
    const auto& medium = actual.input.medium;
    ASSERT_FALSE(medium.bottomMaterials.empty());
    EXPECT_EQ(medium.bottomRange, medium.bathymetry.range);
    EXPECT_NE(medium.bottomMaterials.front().compressionalSpeed, options.bottomMaterials.front().compressionalSpeed);
    EXPECT_DOUBLE_EQ(medium.bottomMaterials.front().shearSpeed, 0.0);
    EXPECT_DOUBLE_EQ(medium.bottomMaterials.front().shearAttenuation, 0.0);
    EXPECT_FALSE(preparer->VerifyData().has_value());
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(preparer->Prepare(3)));
}

TEST(AcousticPreparationTest, NativePlanningBudgetRejectsBeforeArraysAndCacheHitStillCostsResources)
{
    dcp::test::NativeAcousticEnvironmentFixture fixture;
    const auto options = fixture.Options();
    const auto planned = PlanCalculation(NativeParameters());
    ASSERT_TRUE(std::holds_alternative<CalculationPlan>(planned));
    const auto& plan = std::get<CalculationPlan>(planned);
    dcp::environment::EnvironmentReader reader;
    const auto tiny = AcousticEnvironmentPreparer::Create(reader, options, plan, 1);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(tiny));
    EXPECT_EQ(std::get<PreparationFailure>(tiny).code, PreparationCode::kCapacity);
    auto first = AcousticEnvironmentPreparer::Create(reader, options, plan);
    auto cached = AcousticEnvironmentPreparer::Create(reader, options, plan);
    ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(first));
    ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(cached));
    EXPECT_GT(std::get<AcousticEnvironmentPreparer>(first).PlanningSize(), 0U);
    EXPECT_GT(std::get<AcousticEnvironmentPreparer>(cached).PlanningSize(), 0U);
    const auto cachedTiny = AcousticEnvironmentPreparer::Create(reader, options, plan, 1);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(cachedTiny));
    EXPECT_EQ(std::get<PreparationFailure>(cachedTiny).code, PreparationCode::kCapacity);
}

TEST(AcousticPreparationTest, NativeActualAndPotentialSelectionFileChangesRejectWholeCase)
{
    const std::vector<std::filesystem::path> paths{
        "regional.nc",
        "sp_1.nc",
        "GEBCO_2022.nc",
        dcp::test::NativeAcousticEnvironmentFixture::SpeedPath(),
        dcp::test::NativeAcousticEnvironmentFixture::AttenuationPath(),
        dcp::test::NativeAcousticEnvironmentFixture::DensityPath()
    };
    for (const auto& path : paths) {
        SCOPED_TRACE(path.string());
        dcp::test::NativeAcousticEnvironmentFixture fixture;
        const auto options = fixture.Options(true);
        const auto planned = PlanCalculation(NativeParameters());
        ASSERT_TRUE(std::holds_alternative<CalculationPlan>(planned));
        const auto& plan = std::get<CalculationPlan>(planned);
        dcp::environment::EnvironmentReader reader;
        auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
        ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(created))
            << (std::get_if<PreparationFailure>(&created) ? std::get<PreparationFailure>(created).message : "");
        auto& preparer = std::get<AcousticEnvironmentPreparer>(created);
        fixture.Change(path);
        EXPECT_TRUE(preparer.VerifyData().has_value());
        EXPECT_TRUE(std::holds_alternative<PreparationFailure>(preparer.Prepare(0)));
    }
}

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
    return std::get<AcousticEnvironmentPreparer>(created).Prepare(index);
}

TEST(AcousticPreparationTest, ObservationMatchesExtractedOriginalKernelAtEveryDepthAndRange)
{
    std::ifstream input(std::filesystem::path(DCP_ACOUSTIC_FIXTURE_DIRECTORY) / "ObservationExpected.json");
    ASSERT_TRUE(input.good());
    const auto fixture = nlohmann::json::parse(input);
    dcp::environment::SoundSpeedSection section;
    section.depth = fixture.at("depthM").get<std::vector<double>>();
    section.range = fixture.at("rangeM").get<std::vector<double>>();
    const auto history = fixture.at("historyMps").get<std::vector<double>>();
    for (double speed : history) {
        section.speed.insert(section.speed.end(), section.range.size(), speed);
    }
    SoundSpeedObservation observation;
    observation.depth = fixture.at("observationDepthM").get<std::vector<double>>();
    observation.speed = fixture.at("observationMps").get<std::vector<double>>();
    observation.rangeScale = fixture.at("rangeScaleM").get<double>();
    observation.beta = fixture.at("beta").get<double>();
    const auto failure = ApplySoundSpeedObservation(section, observation);
    ASSERT_FALSE(failure.has_value());
    EXPECT_EQ(section.speed, fixture.at("expectedDepthMajor").get<std::vector<double>>());
    const auto unchanged = section.speed;
    observation.rangeScale = 0.0;
    EXPECT_TRUE(ApplySoundSpeedObservation(section, observation).has_value());
    EXPECT_EQ(section.speed, unchanged);
    observation.rangeScale = 3000.0;
    observation.depth[1] = observation.depth[0];
    EXPECT_TRUE(ApplySoundSpeedObservation(section, observation).has_value());
}

TEST(AcousticPreparationTest, PreparesSyntheticAxesAndRejectsMissingBottomOrInvalidSource)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto options = environment.Options();
    dcp::environment::EnvironmentReader reader;
    PreparationCase request;
    request.calculation.longitude = 150.0;
    request.calculation.latitude = 30.0;
    request.calculation.bearings = {90.0};
    request.calculation.maxRange = 5000.0;
    request.calculation.frequency = 500.0;
    request.calculation.sources = SingleSource{100.0};
    request.calculation.rangeStep = 500.0;
    request.calculation.depthStep = 200.0;
    request.calculation.solver.settings.rayCount = 31;
    request.environment = options;
    auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome))
        << (std::get_if<PreparationFailure>(&outcome) ? std::get<PreparationFailure>(outcome).message : "");
    auto prepared = std::get<PreparedSection>(std::move(outcome));
    EXPECT_EQ(prepared.input.grid.rangeCount, 11U);
    EXPECT_DOUBLE_EQ(prepared.input.grid.endRange, 5000.0);
    EXPECT_DOUBLE_EQ(prepared.input.solver.settings.boxRange, 6000.0);
    EXPECT_EQ(prepared.input.medium.soundSpeed.depth.size(), 5U);
    EXPECT_DOUBLE_EQ(prepared.input.medium.soundSpeed.range.front(), -20000000.0);
    EXPECT_DOUBLE_EQ(prepared.input.medium.soundSpeed.range[1], 0.0);
    EXPECT_GE(prepared.input.medium.bathymetry.range.size(), 2U);
    EXPECT_EQ(prepared.input.medium.bottomRange, prepared.input.medium.bathymetry.range);
    EXPECT_EQ(prepared.input.medium.bottomMaterials.size(), prepared.input.medium.bottomRange.size());
    EXPECT_EQ(prepared.preparation.provenance.size(), 3U);
    EXPECT_EQ(prepared.effective.boxRange, 6000.0);
    request.calculation.sources = SingleSource{99999.0};
    const auto belowBottom = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(belowBottom));
    EXPECT_EQ(std::get<PreparationFailure>(belowBottom).code, PreparationCode::kInvalidInput);
    request.calculation.sources = SingleSource{100.0};
    request.environment.bottomRange = {1.0};
    const auto unmatchedBottom = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(unmatchedBottom));
    EXPECT_EQ(std::get<PreparationFailure>(unmatchedBottom).code, PreparationCode::kInvalidInput);
    EXPECT_EQ(std::get<PreparationFailure>(unmatchedBottom).message, "底质剖面必须与实际地形采样轴一一对应");
    request.environment.bottomRange.clear();
    request.environment.bottomMaterials.clear();
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(Prepare(reader, request, 0)));
}

TEST(AcousticPreparationTest, EstimatesPhysicalBytesAndCachesContractWithoutNormalizingSentParameters)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto options = environment.Options();
    CalculationParameters parameters;
    parameters.longitude = 150.0;
    parameters.latitude = 30.0;
    parameters.frequency = 500.0;
    parameters.sources = SingleSource{100.0};
    parameters.bearings = {90.0};
    parameters.maxRange = 5000.0;
    parameters.rangeStep = 500.0;
    parameters.depthStep = 200.0;
    parameters.solver.settings.boxRange = 6000.000123;
    // 未选用的观测无效仍按单源合同忽略，并明确告警。
    options.observation = SoundSpeedObservation{};
    const auto plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    dcp::environment::EnvironmentReader reader;
    auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
    ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(created));
    auto& preparer = std::get<AcousticEnvironmentPreparer>(created);
    EXPECT_EQ(preparer.EstimateResultSize(), 8U * (11U * 34U + 11U + 34U));
    auto outcome = preparer.Prepare(0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    const auto& prepared = std::get<PreparedSection>(outcome);
    EXPECT_EQ(prepared.input.solver.settings.boxRange, parameters.solver.settings.boxRange);
    EXPECT_EQ(prepared.input.solver.settings.step, 0.0);
    EXPECT_EQ(prepared.input.solver.settings.soundSpeedInterpolation, SoundSpeedInterpolation::kLinear);
    auto effective = prepared.input.solver;
    prepared.effective.ApplyTo(effective);
    EXPECT_NE(effective.settings.boxRange, parameters.solver.settings.boxRange);
    EXPECT_GT(effective.settings.step, 0.0);
    EXPECT_EQ(effective.settings.soundSpeedInterpolation, SoundSpeedInterpolation::kQuadratic);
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
    request.calculation.bearings = {90.0};
    request.calculation.frequency = 500.0;
    request.calculation.sources = SingleSource{100.0};
    request.calculation.maxRange = 1000.0;
    request.calculation.rangeStep = 100.0;
    request.calculation.depthStep = 100.0;
    const auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(outcome));
    EXPECT_EQ(std::get<PreparationFailure>(outcome).code, PreparationCode::kInvalidInput);
}
TEST(AcousticPreparationTest, OwnsFrozenIdentityAcrossBearingsAndKeepsInitialEstimates)
{
    CalculationParameters parameters;
    parameters.longitude = 150.0;
    parameters.latitude = 30.0;
    parameters.frequency = 500.0;
    parameters.sources = SingleSource{100.0};
    parameters.bearings = {90.0, 0.0};
    parameters.maxRange = 5000.0;
    parameters.rangeStep = 500.0;
    parameters.depthStep = 200.0;
    const auto plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    for (const bool changeSoundSpeed : {true, false}) {
        SCOPED_TRACE(changeSoundSpeed ? "声速文件" : "地形文件");
        dcp::test::AcousticEnvironmentFixture fixture;
        const auto options = fixture.Options();
        dcp::environment::EnvironmentReader reader;
        auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
        ASSERT_TRUE(std::holds_alternative<AcousticEnvironmentPreparer>(created));
        auto& preparer = std::get<AcousticEnvironmentPreparer>(created);
        const auto resultBytes = preparer.EstimateResultSize();
        const auto environmentBytes = preparer.EstimateEnvironmentSize();
        EXPECT_GT(resultBytes, 0U);
        EXPECT_GT(environmentBytes, 0U);
        EXPECT_FALSE(preparer.VerifyData());
        ASSERT_TRUE(std::holds_alternative<PreparedSection>(preparer.Prepare(0)));

        const auto& selection = changeSoundSpeed ? options.soundSpeed : options.bathymetry;
        const auto layout = changeSoundSpeed ? dcp::environment::DatasetLayout::kDirectSoundSpeed
                                             : dcp::environment::DatasetLayout::kGebco;
        const auto spec = std::get<dcp::environment::DatasetSpec>(dcp::environment::MakeDatasetSpec(layout, selection));
        const auto path = std::filesystem::path(selection.path);
        std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(1));
        // 文件仍是有效数据，但同一准备对象不能切换到新身份；调用者无需自行拼接冻结与准备顺序。
        EXPECT_TRUE(std::holds_alternative<dcp::environment::DatasetInfo>(reader.Inspect(spec)));
        const auto nextBearing = preparer.Prepare(1);
        ASSERT_TRUE(std::holds_alternative<PreparationFailure>(nextBearing));
        EXPECT_EQ(std::get<PreparationFailure>(nextBearing).code, PreparationCode::kDataError);
        const auto failure = preparer.VerifyData();
        ASSERT_TRUE(failure);
        if (failure) {
            EXPECT_EQ(failure->code, PreparationCode::kDataError);
        }
        EXPECT_EQ(preparer.EstimateResultSize(), resultBytes);
        EXPECT_EQ(preparer.EstimateEnvironmentSize(), environmentBytes);
    }
}
TEST(AcousticPreparationTest, CreationRejectsUnreadableDataAndUnboundedResultGrid)
{
    dcp::test::AcousticEnvironmentFixture fixture;
    auto options = fixture.Options();
    CalculationParameters parameters;
    parameters.longitude = 150.0;
    parameters.latitude = 30.0;
    parameters.frequency = 500.0;
    parameters.sources = SingleSource{100.0};
    parameters.bearings = {90.0};
    parameters.maxRange = 5000.0;
    parameters.rangeStep = 1e-9;
    parameters.depthStep = 200.0;
    auto plan = std::get<CalculationPlan>(PlanCalculation(parameters));
    dcp::environment::EnvironmentReader reader;
    auto created = AcousticEnvironmentPreparer::Create(reader, options, plan);
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(created));
    EXPECT_EQ(std::get<PreparationFailure>(created).code, PreparationCode::kCapacity);

    parameters.rangeStep = 500.0;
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
    request.calculation.longitude = 150.0;
    request.calculation.latitude = 30.0;
    request.calculation.bearings = {90.0};
    request.calculation.maxRange = 5000.0;
    request.calculation.frequency = 500.0;
    request.calculation.sources = ActSources{100.0, 150.0};
    request.calculation.rangeStep = 500.0;
    request.calculation.depthStep = 200.0;
    request.calculation.solver = solver;
    request.environment = options;
    const auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    const auto& prepared = std::get<PreparedSection>(outcome);
    EXPECT_EQ(prepared.input.solver.settings.fieldMode, FieldMode::kIncoherent);
    auto effective = prepared.input.solver;
    prepared.effective.ApplyTo(effective);
    EXPECT_EQ(effective.settings.fieldMode, FieldMode::kCoherent);
    EXPECT_EQ(effective.settings.soundSpeedInterpolation, SoundSpeedInterpolation::kQuadratic);
    EXPECT_TRUE(prepared.preparation.provenance.front().observationsApplied);
    const auto& sound = prepared.input.medium.soundSpeed;
    for (std::size_t depth = 0; depth < sound.depth.size(); ++depth) {
        EXPECT_DOUBLE_EQ(sound.speed[depth * sound.range.size()], sound.speed[depth * sound.range.size() + 1]);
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
        ASSERT_GE(actual.range.size(), ranges.size());
        EXPECT_TRUE(std::equal(ranges.begin(), ranges.end(), actual.range.begin()));
        EXPECT_TRUE(std::equal(latitudes.begin(), latitudes.end(), actual.latitudeIndices.begin()));
        EXPECT_TRUE(std::equal(longitudes.begin(), longitudes.end(), actual.longitudeIndices.begin()));
        EXPECT_GE(actual.range.back(), sample.at("maxRangeM").get<double>());
    }
}

}  // namespace
