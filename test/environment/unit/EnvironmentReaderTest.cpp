#include <algorithm>
#include <cmath>
#include <filesystem>
#include <future>
#include <netcdf.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "environment/EnvironmentReader.h"

namespace {
using namespace dcp::environment;
using dcp::acoustic::DatasetLayout;
using dcp::acoustic::DatasetOptions;

void NcCheck(int status)
{
    if (status != NC_NOERR) {
        throw std::runtime_error(nc_strerror(status));
    }
}
class NetcdfFixture
{
public:
    explicit NetcdfFixture(DatasetLayout layout, double shift = 0.0, bool descending = false)
        : m_path(std::filesystem::temp_directory_path() / ("dcp-env-" + dcp::GenerateUuidV4() + ".nc"))
        , m_layout(layout)
    {
        NcCheck(nc_create(m_path.c_str(), NC_NETCDF4 | NC_CLOBBER, &m_file));
        const std::vector<double> longitude = {0.0, 90.0, 180.0, 270.0};
        const std::vector<double> latitude =
            descending ? std::vector<double>{1.0, 0.0, -1.0} : std::vector<double>{-1.0, 0.0, 1.0};
        const bool timed = layout == DatasetLayout::kWoaTemperature || layout == DatasetLayout::kWoaSalinity;
        const std::size_t depthCount = timed ? 102 : 3;
        std::vector<double> depth(depthCount);
        for (std::size_t index = 0; index < depth.size(); ++index) {
            depth[index] = static_cast<double>(index) * 10.0;
        }
        const auto longitudeVariable = Axis("lon", longitude.size());
        const auto latitudeVariable = Axis("lat", latitude.size());
        const auto depthVariable = Axis("depth", depth.size());
        const auto timeVariable = Axis("time", 1);
        std::vector<int> dimensions = {m_dimensions[0], m_dimensions[1]};
        std::string variable = "elevation";
        std::string units = "m";
        if (layout == DatasetLayout::kDirectSoundSpeed) {
            dimensions = {m_dimensions[1], m_dimensions[2], m_dimensions[0]};
            variable = "sp_array";
            units.clear();
        } else if (timed) {
            dimensions = {m_dimensions[2], m_dimensions[3], m_dimensions[0], m_dimensions[1]};
            variable = layout == DatasetLayout::kWoaTemperature ? "t_an" : "s_an";
            units = layout == DatasetLayout::kWoaTemperature ? "degrees_celsius" : "1";
        }
        int valuesVariable = -1;
        NcCheck(nc_def_var(m_file, variable.c_str(), NC_SHORT, static_cast<int>(dimensions.size()), dimensions.data(),
                           &valuesVariable));
        const short fill = -32760;
        NcCheck(nc_put_att_short(m_file, valuesVariable, "_FillValue", NC_SHORT, 1, &fill));
        const double scale = 0.5;
        const double offset = shift + (layout == DatasetLayout::kDirectSoundSpeed ? 1000.0 : 0.0);
        NcCheck(nc_put_att_double(m_file, valuesVariable, "scale_factor", NC_DOUBLE, 1, &scale));
        NcCheck(nc_put_att_double(m_file, valuesVariable, "add_offset", NC_DOUBLE, 1, &offset));
        if (!units.empty()) {
            NcCheck(nc_put_att_text(m_file, valuesVariable, "units", units.size(), units.data()));
        }
        NcCheck(nc_enddef(m_file));
        NcCheck(nc_put_var_double(m_file, longitudeVariable, longitude.data()));
        NcCheck(nc_put_var_double(m_file, latitudeVariable, latitude.data()));
        NcCheck(nc_put_var_double(m_file, depthVariable, depth.data()));
        const double time = 0.0;
        NcCheck(nc_put_var_double(m_file, timeVariable, &time));
        std::size_t count = 12;
        if (layout != DatasetLayout::kGebco) {
            count *= depthCount;
        }
        std::vector<short> values(count, layout == DatasetLayout::kDirectSoundSpeed ? 1000 : 20);
        if (layout == DatasetLayout::kGebco) {
            std::fill(values.begin(), values.end(), -2000);
        }
        if (layout == DatasetLayout::kDirectSoundSpeed) {
            // lat,depth,lon 顺序：在 lat=0、lon=0 的中间深度放入缺测。
            values[(1 * depthCount + 1) * 4] = fill;
        }
        NcCheck(nc_put_var_short(m_file, valuesVariable, values.data()));
        NcCheck(nc_close(m_file));
        m_file = -1;
    }
    ~NetcdfFixture()
    {
        if (m_file >= 0) {
            nc_close(m_file);
        }
        std::error_code error;
        std::filesystem::remove(m_path, error);
    }
    NetcdfFixture(const NetcdfFixture&) = delete;
    NetcdfFixture& operator=(const NetcdfFixture&) = delete;
    DatasetSpec Spec() const
    {
        DatasetOptions options;
        options.layout = m_layout;
        options.path = m_path.string();
        options.datasetId = "合成环境";
        return std::get<DatasetSpec>(MakeDatasetSpec(std::move(options)));
    }
    const std::filesystem::path& Path() const { return m_path; }

private:
    int Axis(const std::string& name, std::size_t size)
    {
        int dimension = -1;
        int variable = -1;
        NcCheck(nc_def_dim(m_file, name.c_str(), size, &dimension));
        NcCheck(nc_def_var(m_file, name.c_str(), NC_DOUBLE, 1, &dimension, &variable));
        m_dimensions.push_back(dimension);
        return variable;
    }
    std::filesystem::path m_path;
    DatasetLayout m_layout;
    int m_file = -1;
    std::vector<int> m_dimensions;
};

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

TEST(EnvironmentReaderTest, WrapsLongitudeSupportsDescendingLatitudeAndBoundsCapacity)
{
    NetcdfFixture fixture(DatasetLayout::kGebco, 0.0, true);
    EnvironmentReader reader;
    const auto outcome = reader.ReadSection(fixture.Spec(), {359.9, 0.0, 90.0, 30000.0});
    ASSERT_TRUE(std::holds_alternative<EnvironmentReadResult>(outcome));
    const auto& field = std::get<ElevationSection>(std::get<EnvironmentReadResult>(outcome).field);
    EXPECT_EQ(field.elevationM, std::vector<double>(2, -1000.0));
    EXPECT_DOUBLE_EQ(field.rangeM.back(), 30000.0);
    EXPECT_TRUE(
        std::holds_alternative<EnvironmentReadFailure>(reader.ReadSection(fixture.Spec(), {0.0, 2.0, 0.0, 0.0})));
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
        {DatasetLayout::kWoaSalinity, "woa23_decav_s00_04.nc"}};
    EnvironmentReader reader;
    for (const auto& [layout, name] : datasets) {
        if (!std::filesystem::exists(root / name)) {
            GTEST_SKIP() << "大型环境数据未配置";
        }
        DatasetOptions options;
        options.layout = layout;
        options.path = (root / name).string();
        options.datasetId = name;
        const auto spec = std::get<DatasetSpec>(MakeDatasetSpec(options));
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
}  // namespace
