#include <cmath>
#include <fstream>
#include <memory>
#include <variant>

#include <gtest/gtest.h>

#include "environment/Environment.h"
#include "support/EnvNativeFixture.h"

namespace dcp::environment {
namespace {
class EnvironmentNativeSessionTest : public ::testing::Test
{
protected:
    SectionEnvironmentSession Open(EnvironmentReader& reader, const SectionEnvironmentRequest& request)
    {
        auto outcome = reader.OpenSections(request);
        if (const auto* failure = std::get_if<EnvironmentReadFailure>(&outcome)) {
            throw std::runtime_error(failure->message);
        }
        return std::get<SectionEnvironmentSession>(std::move(outcome));
    }
};

TEST_F(EnvironmentNativeSessionTest, FreezesAllDirectionsAndSeparatesActualAndPotentialResources)
{
    const test::EnvNativeFixture fixture;
    EnvironmentReader reader;
    auto regional = Open(reader, fixture.Request(true));
    EXPECT_EQ(regional.SectionCount(), 4U);
    EXPECT_EQ(regional.Sources().size(), 5U);
    EXPECT_EQ(regional.FrozenSources().size(), 6U);
    const auto* plan = regional.Plan(0);
    ASSERT_NE(plan, nullptr);
    ASSERT_EQ(plan->soundSpeed.labelRange.size(), 7U);
    EXPECT_NE(plan->soundSpeed.labelRange.back(), plan->soundSpeed.geographicRange.back());
    EXPECT_EQ(plan->attenuation.geographicDistance, plan->bathymetry.geographicDistance);
    EXPECT_EQ(plan->attenuation.labelRange, plan->bathymetry.labelRange);
    EXPECT_EQ(regional.Plan(4), nullptr);
    EXPECT_TRUE(std::holds_alternative<EnvironmentReadFailure>(regional.ReadSection(4)));
    auto partial = Open(reader, fixture.Request(true, true));
    EXPECT_EQ(std::filesystem::path(partial.Sources().front().path).filename(), "sp_1.nc");
    EXPECT_EQ(partial.FrozenSources().size(), 6U);
    for (std::size_t index = 0; index < partial.SectionCount(); ++index) {
        const auto* selected = partial.Plan(index);
        ASSERT_NE(selected, nullptr);
        EXPECT_EQ(selected->soundSpeed.labelRange.size(), 6U);
        EXPECT_DOUBLE_EQ(selected->soundSpeed.geographicDistance, partial.Plan(0)->soundSpeed.geographicDistance);
    }
}

TEST_F(EnvironmentNativeSessionTest, OutlivesReaderAndPreservesDuplicateDirectionSlots)
{
    const test::EnvNativeFixture fixture;
    auto request = fixture.Request();
    request.bearings = {90.0, 90.0, 0.0};
    auto reader = std::make_unique<EnvironmentReader>();
    auto session = Open(*reader, request);
    reader.reset();
    EXPECT_EQ(session.SectionCount(), 3U);
    EXPECT_EQ(session.Plan(0)->soundSpeed.longitudeIndices, session.Plan(1)->soundSpeed.longitudeIndices);
    EXPECT_FALSE(session.VerifySources());
    const auto result = session.ReadSection(1);
    ASSERT_TRUE(std::holds_alternative<EnvironmentSection>(result));
    EXPECT_EQ(std::get<EnvironmentSection>(result).materials.range, session.Plan(1)->bathymetry.labelRange);
}

TEST_F(EnvironmentNativeSessionTest, AppliesSourceSpecificMissingRulesAndKeepsActualMaterialNan)
{
    const test::EnvNativeFixture fixture(true);
    EnvironmentReader reader;
    for (const bool isRegional : {false, true}) {
        auto session = Open(reader, fixture.Request(isRegional));
        bool sawNegative = false;
        bool sawTopMissing = false;
        bool sawMaterialMissing = false;
        for (std::size_t index = 0; index < session.SectionCount(); ++index) {
            auto outcome = session.ReadSection(index);
            ASSERT_TRUE(std::holds_alternative<EnvironmentSection>(outcome));
            const auto& section = std::get<EnvironmentSection>(outcome);
            const auto* plan = session.Plan(index);
            ASSERT_NE(plan, nullptr);
            const auto points = section.soundSpeed.range.size();
            for (std::size_t point = 0; point < points; ++point) {
                const auto variant = plan->soundSpeed.longitudeIndices[point] % 6;
                if (variant == 1) {
                    sawNegative = true;
                    EXPECT_EQ(section.validSoundDepthCounts[point], isRegional ? 2U : 9U);
                    if (!isRegional) {
                        EXPECT_EQ(section.soundSpeed.speed[2 * points + point], -7.0);
                    }
                }
                if (variant == 3) {
                    sawTopMissing = true;
                    EXPECT_EQ(section.validSoundDepthCounts[point], 0U);
                    for (std::size_t depth = 0; depth < 9; ++depth) {
                        EXPECT_EQ(section.soundSpeed.speed[depth * points + point], 1500.0);
                    }
                }
            }
            for (const auto value : section.materials.attenuation) {
                sawMaterialMissing = sawMaterialMissing || std::isnan(value);
            }
        }
        EXPECT_TRUE(sawNegative);
        EXPECT_TRUE(sawTopMissing);
        EXPECT_TRUE(sawMaterialMissing);
    }
}

TEST_F(EnvironmentNativeSessionTest, WritesNanForOutsideMaterialIndicesRatherThanUsingUnwrittenTailDefaults)
{
    const test::EnvNativeFixture fixture(false, true);
    EnvironmentReader reader;
    auto session = Open(reader, fixture.Request());
    for (std::size_t index = 0; index < session.SectionCount(); ++index) {
        auto outcome = session.ReadSection(index);
        ASSERT_TRUE(std::holds_alternative<EnvironmentSection>(outcome));
        const auto& section = std::get<EnvironmentSection>(outcome);
        const auto* plan = session.Plan(index);
        ASSERT_NE(plan, nullptr);
        for (std::size_t point = 0; point < section.materials.range.size(); ++point) {
            EXPECT_EQ(plan->attenuation.latitudeIndices[point], -1);
            EXPECT_TRUE(std::isnan(section.materials.compressionalSpeed[point]));
            EXPECT_TRUE(std::isnan(section.materials.attenuation[point]));
            EXPECT_TRUE(std::isnan(section.materials.density[point]));
        }
    }
}

TEST_F(EnvironmentNativeSessionTest, RejectsPlanningBudgetOnColdAndWarmCacheAndReportsRealIoFailures)
{
    const test::EnvNativeFixture fixture;
    EnvironmentReader reader;
    auto request = fixture.Request();
    for (const bool warm : {false, true}) {
        if (warm) {
            auto session = Open(reader, request);
            EXPECT_GT(session.PlanningSize(), 0U);
        }
        const auto limited = reader.OpenSections(request, 1);
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(limited));
        EXPECT_EQ(std::get<EnvironmentReadFailure>(limited).code, EnvironmentReadCode::kCapacity);
    }
    std::filesystem::remove(fixture.Root() / "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc");
    const auto absent = reader.OpenSections(request);
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(absent));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(absent).code, EnvironmentReadCode::kIoError);
    request.calendarMonth = 0;
    EXPECT_TRUE(std::holds_alternative<EnvironmentReadFailure>(reader.OpenSections(request)));
}

TEST_F(EnvironmentNativeSessionTest, DetectsSameSizeMutationAndPotentialFallbackChange)
{
    const test::EnvNativeFixture fixture;
    EnvironmentReader reader;
    auto session = Open(reader, fixture.Request(true));
    // global并未成为实际数组来源，仍是已冻结的潜在回退选择资源。
    std::fstream stream(fixture.Root() / "sp_1.nc", std::ios::in | std::ios::out | std::ios::binary);
    stream.seekg(-1, std::ios::end);
    char value = 0;
    stream.read(&value, 1);
    stream.seekp(-1, std::ios::end);
    stream.put(static_cast<char>(value ^ 1));
    stream.close();
    const auto changed = session.VerifySources();
    if (!changed) {
        FAIL() << "冻结的潜在回退资源变化必须被识别";
    }
    EXPECT_EQ(changed->code, EnvironmentReadCode::kDatasetChanged);
    EXPECT_TRUE(std::holds_alternative<EnvironmentReadFailure>(session.ReadSection(0)));
}
TEST_F(EnvironmentNativeSessionTest, DetectsEachActualSourceReplacementAndDeletionWithoutRefreshingFrozenSelection)
{
    for (std::size_t sourceIndex = 0; sourceIndex < 5; ++sourceIndex) {
        SCOPED_TRACE(sourceIndex);
        const test::EnvNativeFixture fixture;
        EnvironmentReader reader;
        auto session = Open(reader, fixture.Request());
        const std::filesystem::path path(session.Sources()[sourceIndex].path);
        const auto replacement = path.string() + ".replacement";
        std::filesystem::copy_file(path, replacement);
        std::filesystem::rename(replacement, path);
        auto changed = session.VerifySources();
        if (!changed) {
            FAIL() << "冻结的实际来源被替换后必须报告变化";
        }
        EXPECT_EQ(changed->code, EnvironmentReadCode::kDatasetChanged);
        std::filesystem::remove(path);
        changed = session.VerifySources();
        if (!changed) {
            FAIL() << "冻结的实际来源被删除后必须报告变化";
        }
        EXPECT_EQ(changed->code, EnvironmentReadCode::kDatasetChanged);
    }
}

TEST_F(EnvironmentNativeSessionTest, SelectsMonthAndNearestFrequencyAndRejectsWrongRawLayout)
{
    const test::EnvNativeFixture fixture;
    EnvironmentReader reader;
    auto request = fixture.Request();
    request.calendarMonth = 12;
    request.frequency = 1300.0;
    auto session = Open(reader, request);
    EXPECT_EQ(std::filesystem::path(session.Sources()[2].path).filename(), "99991299999999_GLOBAL_from101_HJ_SSS.nc");
    EXPECT_EQ(
        std::filesystem::path(session.Sources()[3].path).filename(), "99991299999999_GLOBAL_from101_HJ_SSA_freq1000.nc"
    );
    request.frequency = 1300.1;
    auto higher = Open(reader, request);
    EXPECT_EQ(
        std::filesystem::path(higher.Sources()[3].path).filename(), "99991299999999_GLOBAL_from101_HJ_SSA_freq1600.nc"
    );
    request.soundSpeed.path = request.bathymetry.path;
    const auto badLayout = reader.OpenSections(request);
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(badLayout));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(badLayout).code, EnvironmentReadCode::kInvalidDataset);
}
}  // namespace
}  // namespace dcp::environment
