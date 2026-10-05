#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <future>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <netcdf.h>

#include "environment/EnvironmentReader.h"
#include "support/EnvironmentFixture.h"

namespace {
std::atomic<std::size_t> g_columnReads{0};
}
extern "C" int __real_nc_get_vara_double(int, int, const std::size_t*, const std::size_t*, double*);
extern "C" int __wrap_nc_get_vara_double(
    int file, int variable, const std::size_t* start, const std::size_t* count, double* values
)
{
    ++g_columnReads;
    return __real_nc_get_vara_double(file, variable, start, count, values);
}

namespace {
using namespace dcp::environment;

using dcp::test::NetcdfFixture;

TEST(EnvironmentReaderTest, NormalizesNativeLayoutsAndRejectsInvalidSelections)
{
    struct ExpectedLayout
    {
        DatasetLayout layout;
        const char* quantity;
        const char* variable;
    };
    for (const auto& expected :
         {ExpectedLayout{DatasetLayout::kGebco, "elevation.m", "elevation"},
          ExpectedLayout{DatasetLayout::kDirectSoundSpeed, "sound_speed.m_per_s", "sp_array"},
          ExpectedLayout{DatasetLayout::kWoaTemperature, "temperature.celsius", "t_an"},
          ExpectedLayout{DatasetLayout::kWoaSalinity, "salinity.practical", "s_an"}}) {
        DatasetSelection selection;
        selection.path = "/source.nc";
        selection.datasetId = "native-source";
        const auto outcome = MakeDatasetSpec(expected.layout, selection);
        ASSERT_TRUE(std::holds_alternative<DatasetSpec>(outcome));
        const auto& spec = std::get<DatasetSpec>(outcome);
        EXPECT_EQ(spec.quantity, expected.quantity);
        EXPECT_EQ(spec.valueVariable, expected.variable);
        EXPECT_EQ(spec.layout, expected.layout);
    }
    DatasetSelection invalid;
    invalid.path = "/source.nc";
    invalid.datasetId = "native-source";
    // 故意构造合同外枚举，验证输入边界拒绝未知布局。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    auto outcome = MakeDatasetSpec(static_cast<DatasetLayout>(999), invalid);
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(outcome));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(outcome).code, EnvironmentReadCode::kInvalidInput);
    invalid.longitudeVariable.clear();
    outcome = MakeDatasetSpec(DatasetLayout::kGebco, invalid);
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(outcome));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(outcome).code, EnvironmentReadCode::kInvalidInput);
}

TEST(EnvironmentReaderTest, SharedSelectionOwnsEveryCustomField)
{
    DatasetSelection selection;
    selection.path = "/owned/source.nc";
    selection.datasetId = "custom";
    selection.valueVariable = "custom_value";
    selection.longitudeVariable = "longitude";
    selection.latitudeVariable = "latitude";
    selection.depthVariable = "level";
    selection.timeVariable = "record";
    selection.timeIndex = 7;
    const auto spec = std::get<DatasetSpec>(MakeDatasetSpec(DatasetLayout::kWoaTemperature, selection));
    selection = {};
    EXPECT_EQ(spec.selection.path, "/owned/source.nc");
    EXPECT_EQ(spec.selection.datasetId, "custom");
    EXPECT_EQ(spec.valueVariable, "custom_value");
    EXPECT_EQ(spec.selection.longitudeVariable, "longitude");
    EXPECT_EQ(spec.selection.latitudeVariable, "latitude");
    EXPECT_EQ(spec.selection.depthVariable, "level");
    EXPECT_EQ(spec.selection.timeVariable, "record");
    EXPECT_EQ(spec.selection.timeIndex, 7U);
}
TEST(EnvironmentReaderTest, CacheSeparatesWoaLayoutsForSameFileAndVariable)
{
    NetcdfFixture fixture(DatasetLayout::kWoaSalinity);
    EnvironmentReader reader;
    auto salinity = fixture.Spec();
    salinity.selection.valueVariable = "s_an";
    ASSERT_TRUE(std::holds_alternative<DatasetInfo>(reader.Inspect(salinity)));
    auto temperature = std::get<DatasetSpec>(MakeDatasetSpec(DatasetLayout::kWoaTemperature, salinity.selection));
    auto inspected = reader.Inspect(temperature);
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(inspected));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(inspected).code, EnvironmentReadCode::kInvalidDataset);
    EXPECT_TRUE(std::holds_alternative<DatasetInfo>(reader.Inspect(salinity)));
}

TEST(SectionSamplingTest, GlobalFastZeroLongitudeSelectsFirstColumnAcrossEquivalentTurns)
{
    DatasetInfo info;
    info.longitudeDeg = {0.0, 90.0, 180.0, 270.0};
    info.latitudeDeg = {-1.0, 0.0, 1.0};
    for (const double longitude : {-360.0, 0.0, 360.0}) {
        const auto outcome = SampleSection(info, {longitude, 0.0, 90.0, 0.0}, SamplingRule::kGlobalFast);
        ASSERT_TRUE(std::holds_alternative<GeographicSamples>(outcome));
        const auto& samples = std::get<GeographicSamples>(outcome);
        EXPECT_EQ(samples.rangeM, std::vector<double>{0.0});
        EXPECT_EQ(samples.longitudeIndices, std::vector<std::size_t>{0});
    }
    std::reverse(info.longitudeDeg.begin(), info.longitudeDeg.end());
    const auto descending = SampleSection(info, {0.0, 0.0, 90.0, 0.0}, SamplingRule::kGlobalFast);
    ASSERT_TRUE(std::holds_alternative<GeographicSamples>(descending));
    EXPECT_EQ(std::get<GeographicSamples>(descending).longitudeIndices, std::vector<std::size_t>{3});
}

TEST(EnvironmentReaderTest, ReadsReorderedColumnsAndPreservesMissingBeforeScaling)
{
    NetcdfFixture fixture(DatasetLayout::kDirectSoundSpeed);
    EnvironmentReader reader;
    auto outcome = reader.ReadSection(fixture.Spec(), {0.0, 0.0, 90.0, 0.0});
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(outcome));
    const auto& result = std::get<EnvironmentReadResult>(outcome);
    const auto& field = std::get<SoundSpeedSection>(result.field);
    EXPECT_EQ(field.depthM, (std::vector<double>{0.0, 10.0, 20.0}));
    ASSERT_EQ(field.speedMps.size(), 3U);
    EXPECT_DOUBLE_EQ(field.speedMps[0], 1500.0);
    EXPECT_TRUE(std::isnan(field.speedMps[1]));
    EXPECT_DOUBLE_EQ(field.speedMps[2], 1500.0);
    EXPECT_EQ(result.provenance.quantity, "sound_speed.m_per_s.layout_convention");
    EXPECT_FALSE(result.provenance.fingerprint.empty());
    EXPECT_EQ(result.provenance.datasetId, "合成环境");
    EXPECT_EQ(result.provenance.timeIndex, 0U);
}

TEST(EnvironmentReaderTest, ReadsAll102WoaLayersAndRejectsUnavailableTime)
{
    EnvironmentReader reader;
    for (const auto layout : {DatasetLayout::kWoaTemperature, DatasetLayout::kWoaSalinity}) {
        NetcdfFixture fixture(layout);
        const auto outcome = reader.ReadSection(fixture.Spec(), {-90.0, 0.0, 90.0, 0.0});
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(outcome));
        const auto& field = std::get<EnvironmentReadResult>(outcome).field;
        if (layout == DatasetLayout::kWoaTemperature) {
            const auto& temperature = std::get<TemperatureSection>(field);
            EXPECT_EQ(temperature.depthM.size(), 102U);
            EXPECT_EQ(temperature.temperatureC, std::vector<double>(102, 10.0));
        } else {
            EXPECT_EQ(std::get<SalinitySection>(field).practicalSalinity, std::vector<double>(102, 10.0));
        }
        auto spec = fixture.Spec();
        spec.selection.timeIndex = 1;
        const auto invalid = reader.Inspect(spec);
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(invalid));
        EXPECT_EQ(std::get<EnvironmentReadFailure>(invalid).code, EnvironmentReadCode::kInvalidInput);
    }
}

TEST(EnvironmentReaderTest, ReadsActualNonzeroTimeIndexAcrossCachedWoaMetadata)
{
    EnvironmentReader reader;
    for (const auto layout : {DatasetLayout::kWoaTemperature, DatasetLayout::kWoaSalinity}) {
        NetcdfFixture fixture(layout, 0.0, false, dcp::test::FixtureGrid::kGlobal, 2);
        auto spec = fixture.Spec();
        ASSERT_TRUE(std::holds_alternative<DatasetInfo>(reader.Inspect(spec)));
        spec.selection.timeIndex = 1;
        const auto selected = reader.ReadSection(spec, {-90.0, 0.0, 90.0, 0.0});
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(selected));
        const auto& result = std::get<EnvironmentReadResult>(selected);
        EXPECT_EQ(result.provenance.timeIndex, 1U);
        if (layout == DatasetLayout::kWoaTemperature) {
            EXPECT_EQ(std::get<TemperatureSection>(result.field).temperatureC, std::vector<double>(102, 20.0));
        } else {
            EXPECT_EQ(std::get<SalinitySection>(result.field).practicalSalinity, std::vector<double>(102, 20.0));
        }
        spec.selection.timeIndex = 0;
        const auto first = reader.ReadSection(spec, {-90.0, 0.0, 90.0, 0.0});
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(first));
        if (layout == DatasetLayout::kWoaTemperature) {
            EXPECT_EQ(
                std::get<TemperatureSection>(std::get<EnvironmentReadResult>(first).field).temperatureC,
                std::vector<double>(102, 10.0)
            );
        } else {
            EXPECT_EQ(
                std::get<SalinitySection>(std::get<EnvironmentReadResult>(first).field).practicalSalinity,
                std::vector<double>(102, 10.0)
            );
        }
    }
}

TEST(EnvironmentReaderTest, WrapsLongitudeSupportsDescendingLatitudeAndBoundsCapacity)
{
    NetcdfFixture fixture(DatasetLayout::kGebco, 0.0, true);
    EnvironmentReader reader;
    const auto outcome = reader.ReadSection(fixture.Spec(), {359.9, 0.0, 90.0, 30000.0});
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(outcome));
    const auto& field = std::get<ElevationSection>(std::get<EnvironmentReadResult>(outcome).field);
    EXPECT_EQ(field.elevationM, std::vector<double>(2, -1000.0));
    EXPECT_DOUBLE_EQ(field.rangeM.back(), 30000.0);
    EXPECT_TRUE(std::holds_alternative<EnvironmentReadFailure>(reader.ReadSection(fixture.Spec(), {0.0, 2.0, 0.0, 0.0}))
    );
    EnvironmentReader limited({1, 128, 1, 1});
    const auto tooLarge = limited.ReadSection(fixture.Spec(), {0.0, 0.0, 90.0, 30000.0});
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(tooLarge));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(tooLarge).code, EnvironmentReadCode::kCapacity);
}

TEST(EnvironmentReaderTest, InvalidatesReplacementAndSerializesDifferentReaderObjects)
{
    NetcdfFixture fixture(DatasetLayout::kGebco);
    EnvironmentReader first;
    const auto original = first.Inspect(fixture.Spec());
    ASSERT_TRUE(std::holds_alternative<DatasetInfo>(original));
    NetcdfFixture replacement(DatasetLayout::kGebco, 100.0);
    std::filesystem::rename(replacement.Path(), fixture.Path());
    const auto updated = first.Inspect(fixture.Spec());
    ASSERT_TRUE(std::holds_alternative<DatasetInfo>(updated));
    EXPECT_NE(std::get<DatasetInfo>(original).fingerprint, std::get<DatasetInfo>(updated).fingerprint);
    auto run = [&fixture](EnvironmentReader& reader) {
        for (int index = 0; index < 8; ++index) {
            auto outcome = reader.ReadSection(fixture.Spec(), {0.0, 0.0, 0.0, 0.0});
            if (!std::holds_alternative<EnvironmentReadResult>(outcome)) {
                return false;
            }
            const auto& field = std::get<ElevationSection>(std::get<EnvironmentReadResult>(outcome).field);
            if (field.elevationM != std::vector<double>{-900.0}) {
                return false;
            }
        }
        return true;
    };
    EnvironmentReader second;
    auto task = std::async(std::launch::async, [&]() { return run(first); });
    EXPECT_TRUE(run(second));
    EXPECT_TRUE(task.get());
}

TEST(EnvironmentReaderTest, InspectsAndReadsLocalWindowsFromFourRepositoryDatasets)
{
    const std::filesystem::path root(DCP_ENVIRONMENT_DATA_DIRECTORY);
    const std::vector<std::pair<DatasetLayout, std::string>> datasets = {
        {DatasetLayout::kGebco, "GEBCO_2026.nc"},
        {DatasetLayout::kDirectSoundSpeed, "sp_1.nc"},
        {DatasetLayout::kWoaTemperature, "woa23_decav_t00_04.nc"},
        {DatasetLayout::kWoaSalinity, "woa23_decav_s00_04.nc"}
    };
    EnvironmentReader reader;
    for (const auto& [layout, name] : datasets) {
        if (!std::filesystem::exists(root / name)) {
            GTEST_SKIP() << "大型环境数据未配置";
        }
        DatasetSelection options;
        options.path = (root / name).string();
        options.datasetId = name;
        const auto spec = std::get<DatasetSpec>(MakeDatasetSpec(layout, options));
        const auto info = reader.Inspect(spec);
        ASSERT_TRUE(std::holds_alternative<DatasetInfo>(info))
            << (std::get_if<EnvironmentReadFailure>(&info) ? std::get<EnvironmentReadFailure>(info).message : name);
        const auto result = reader.ReadSection(spec, {150.0, 30.0, 90.0, 1000.0});
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(result))
            << (std::get_if<EnvironmentReadFailure>(&result) ? std::get<EnvironmentReadFailure>(result).message : name);
        EXPECT_EQ(std::get<EnvironmentReadResult>(result).provenance.datasetId, name);
        if (layout == DatasetLayout::kDirectSoundSpeed) {
            EXPECT_EQ(std::get<DatasetInfo>(info).depthM.size(), 78U);
        }
        if (layout == DatasetLayout::kWoaTemperature || layout == DatasetLayout::kWoaSalinity) {
            EXPECT_EQ(std::get<DatasetInfo>(info).depthM.size(), 102U);
            EXPECT_EQ(std::get<DatasetInfo>(info).timeCount, 1U);
        }
    }
}
TEST(SectionSamplingTest, HugeFiniteBearingMatchesNormalizedAndPolarSectionsCoverRange)
{
    DatasetInfo info;
    for (int index = -180; index <= 180; ++index) {
        info.longitudeDeg.push_back(index);
    }
    for (int index = -90; index <= 90; ++index) {
        info.latitudeDeg.push_back(index);
    }
    for (const auto rule : {SamplingRule::kNearest, SamplingRule::kGlobalFast}) {
        const auto huge = SampleSection(info, {0.0, 0.0, 1e308, 10000.0}, rule);
        const auto normalized = SampleSection(info, {0.0, 0.0, std::remainder(1e308, 360.0), 10000.0}, rule);
        ASSERT_TRUE(std::holds_alternative<GeographicSamples>(huge));
        ASSERT_TRUE(std::holds_alternative<GeographicSamples>(normalized));
        EXPECT_EQ(
            std::get<GeographicSamples>(huge).longitudeIndices, std::get<GeographicSamples>(normalized).longitudeIndices
        );
        EXPECT_EQ(
            std::get<GeographicSamples>(huge).latitudeIndices, std::get<GeographicSamples>(normalized).latitudeIndices
        );
    }
    for (const auto latitude : {-85.0, 85.0}) {
        for (const auto bearing : {90.0, 180.0, 270.0}) {
            const auto outcome = SampleSection(info, {0.0, latitude, bearing, 1000000.0}, SamplingRule::kGlobalFast);
            ASSERT_TRUE(std::holds_alternative<GeographicSamples>(outcome));
            EXPECT_GE(std::get<GeographicSamples>(outcome).rangeM.back(), 1000000.0);
        }
    }
}
void RewriteSoundFixture(const NetcdfFixture& fixture, nc_type type, bool sharedCoordinate)
{
    int file = -1;
    dcp::test::NcCheck(nc_create(fixture.Path().c_str(), NC_NETCDF4 | NC_CLOBBER, &file));
    try {
        int dimensions[3]{};
        int axes[3]{};
        const char* names[] = {"lon", "lat", "depth"};
        for (int index = 0; index < 3; ++index) {
            dcp::test::NcCheck(nc_def_dim(file, names[index], 3, &dimensions[index]));
            const auto dimension = sharedCoordinate && index == 1 ? dimensions[0] : dimensions[index];
            dcp::test::NcCheck(nc_def_var(file, names[index], NC_DOUBLE, 1, &dimension, &axes[index]));
        }
        int variable = -1;
        dcp::test::NcCheck(nc_def_var(file, "sp_array", type, 3, dimensions, &variable));
        const double scale = 0.02;
        const double offset = 1000.0;
        const double missing = -999.0;
        dcp::test::NcCheck(nc_put_att_double(file, variable, "scale_factor", NC_DOUBLE, 1, &scale));
        dcp::test::NcCheck(nc_put_att_double(file, variable, "add_offset", NC_DOUBLE, 1, &offset));
        dcp::test::NcCheck(nc_put_att_double(file, variable, "missing_value", NC_DOUBLE, 1, &missing));
        dcp::test::NcCheck(nc_enddef(file));
        const double horizontal[] = {-1.0, 0.0, 1.0};
        const double depth[] = {0.0, 10.0, 20.0};
        for (int index = 0; index < 3; ++index) {
            dcp::test::NcCheck(nc_put_var_double(file, axes[index], index == 2 ? depth : horizontal));
        }
        dcp::test::NcCheck(nc_close(file));
    } catch (...) {
        nc_close(file);
        throw;
    }
}
TEST(EnvironmentReaderTest, RecognizesAllNumericDefaultFillTypesBeforeScalingEvenWithMissingAttribute)
{
    for (const auto type :
         {NC_BYTE, NC_SHORT, NC_INT, NC_UBYTE, NC_USHORT, NC_UINT, NC_INT64, NC_UINT64, NC_FLOAT, NC_DOUBLE}) {
        NetcdfFixture fixture(DatasetLayout::kDirectSoundSpeed);
        RewriteSoundFixture(fixture, type, false);
        EnvironmentReader reader;
        const auto outcome = reader.ReadSection(fixture.Spec(), {0.0, 0.0, 0.0, 0.0});
        ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(outcome)) << "数值类型=" << type;
        const auto& values = std::get<SoundSpeedSection>(std::get<EnvironmentReadResult>(outcome).field).speedMps;
        EXPECT_TRUE(std::all_of(values.begin(), values.end(), [](double value) { return std::isnan(value); }));
    }
}
TEST(EnvironmentReaderTest, RejectsSharedCoordinateDimensionAndUnusedDataDimension)
{
    NetcdfFixture fixture(DatasetLayout::kDirectSoundSpeed);
    RewriteSoundFixture(fixture, NC_SHORT, true);
    EnvironmentReader reader;
    const auto outcome = reader.Inspect(fixture.Spec());
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadFailure>(outcome));
    EXPECT_EQ(std::get<EnvironmentReadFailure>(outcome).code, EnvironmentReadCode::kInvalidDataset);
}
TEST(EnvironmentReaderTest, ReadsRepeatedGridColumnOnlyOnceAndAllowsSameReaderConcurrency)
{
    NetcdfFixture fixture(DatasetLayout::kDirectSoundSpeed);
    EnvironmentReader reader;
    g_columnReads = 0;
    const auto outcome = reader.ReadSection(fixture.Spec(), {0.0, 0.0, 90.0, 1000.0});
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(outcome));
    const auto& field = std::get<SoundSpeedSection>(std::get<EnvironmentReadResult>(outcome).field);
    ASSERT_EQ(field.rangeM.size(), 2U);
    EXPECT_EQ(g_columnReads.load(), 1U);
    for (std::size_t depth = 0; depth < field.depthM.size(); ++depth) {
        const auto first = field.speedMps[depth * 2];
        const auto second = field.speedMps[depth * 2 + 1];
        EXPECT_TRUE(first == second || (std::isnan(first) && std::isnan(second)));
    }
    auto first =
        std::async(std::launch::async, [&] { return reader.ReadSection(fixture.Spec(), {0.0, 0.0, 90.0, 1000.0}); });
    auto second = reader.ReadSection(fixture.Spec(), {0.0, 0.0, 90.0, 1000.0});
    EXPECT_TRUE(std::holds_alternative<EnvironmentReadResult>(first.get()));
    EXPECT_TRUE(std::holds_alternative<EnvironmentReadResult>(second));
}
}  // namespace
