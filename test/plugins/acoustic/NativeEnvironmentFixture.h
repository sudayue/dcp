#ifndef DCP_TEST_PLUGINS_ACOUSTIC_NATIVE_ENVIRONMENT_FIXTURE_H
#define DCP_TEST_PLUGINS_ACOUSTIC_NATIVE_ENVIRONMENT_FIXTURE_H

#include <chrono>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <netcdf.h>

#include "calculation/EnvironmentOptions.h"
#include "infra/identity/Uuid.h"

namespace dcp::test {
/** @brief 独占临时原格式文件；只生成测试值，不实现读取、地理或物理参考算法。 */
class NativeAcousticEnvironmentFixture final
{
public:
    NativeAcousticEnvironmentFixture()
        : m_root(std::filesystem::temp_directory_path() / ("dcp-native-acoustic-" + GenerateUuidV4()))
    {
        try {
            std::filesystem::create_directories(m_root);
            Write("sp_1.nc", "sp_array", NC_DOUBLE, 20.4, 81, true);
            Write("regional.nc", "SVEL", NC_FLOAT, 20.4, 61, true);
            Write("partial.nc", "SVEL", NC_FLOAT, 20.8, 21, true);
            Write("GEBCO_2022.nc", "elevation", NC_SHORT, 20.4, 81, false);
            Write(SpeedPath(), "SSS", NC_FLOAT, 20.4, 81, false);
            Write(AttenuationPath(), "ALPHA", NC_FLOAT, 20.4, 81, false);
            Write(
                "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq500.nc", "ALPHA", NC_FLOAT, 20.4,
                81, false
            );
            Write(DensityPath(), "SD", NC_FLOAT, 20.4, 81, false);
        } catch (...) {
            Cleanup();
            throw;
        }
    }
    ~NativeAcousticEnvironmentFixture() { Cleanup(); }
    NativeAcousticEnvironmentFixture(const NativeAcousticEnvironmentFixture&) = delete;
    NativeAcousticEnvironmentFixture& operator=(const NativeAcousticEnvironmentFixture&) = delete;
    const std::filesystem::path& Root() const noexcept { return m_root; }
    std::filesystem::path Path(const std::filesystem::path& relative) const { return m_root / relative; }
    acoustic_plugin::EnvironmentOptions Options(bool regional = false, bool partial = false) const
    {
        acoustic_plugin::EnvironmentOptions options;
        options.soundSpeed.datasetId = "native-sound";
        options.soundSpeed.path = Path("sp_1.nc").string();
        acoustic_plugin::NativeResourceOptions resources;
        resources.resourceRoot = m_root.string();
        if (regional) {
            options.soundSpeed.path = Path(partial ? "partial.nc" : "regional.nc").string();
            resources.soundSpeedLayout = environment::SoundSpeedLayout::kRegionalDepthLatLon;
        }
        options.nativeResources = std::move(resources);
        options.bathymetry.datasetId = "native-bottom";
        options.bathymetry.path = Path("GEBCO_2022.nc").string();
        // generic准备回归仍可借用显式底质；原格式生产取文件材料，不能伪报这组值为实际来源。
        options.bottomMaterials = {{1800.0, 0.9, 0.0, 0.0, 2.2}};
        return options;
    }
    /** @brief 将完整测试家族复制到调用者临时目录；既有文件不覆盖，不删除目标。 */
    void ExportTo(const std::filesystem::path& directory) const
    {
        std::filesystem::create_directories(directory);
        for (const auto& entry : std::filesystem::directory_iterator(m_root)) {
            std::filesystem::copy(
                entry.path(), directory / entry.path().filename(), std::filesystem::copy_options::recursive
            );
        }
    }
    static std::filesystem::path SpeedPath() { return "SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc"; }
    static std::filesystem::path AttenuationPath()
    {
        return "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq1000.nc";
    }
    static std::filesystem::path DensityPath() { return "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc"; }
    void Change(const std::filesystem::path& relative) const
    {
        const auto path = Path(relative);
        std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(1));
    }
    /** @brief 修改地形测试值，正waterDepth转为原elevation；仅测试夹具生成值，不实现读取规则。 */
    void SetWaterDepth(double waterDepth) const
    {
        int file = -1;
        Check(nc_open(Path("GEBCO_2022.nc").c_str(), NC_WRITE, &file));
        try {
            int variable = -1;
            Check(nc_inq_varid(file, "elevation", &variable));
            const std::vector<double> values(81 * 81, -waterDepth);
            Check(nc_put_var_double(file, variable, values.data()));
            Check(nc_close(file));
            file = -1;
        } catch (...) {
            if (file >= 0) {
                nc_close(file);
            }
            throw;
        }
    }
    void SetMaterialNaN(const std::filesystem::path& relative, const char* quantity) const
    {
        int file = -1;
        Check(nc_open(Path(relative).c_str(), NC_WRITE, &file));
        try {
            int variable = -1;
            Check(nc_inq_varid(file, quantity, &variable));
            const std::vector<float> values(81 * 81, std::numeric_limits<float>::quiet_NaN());
            Check(nc_put_var_float(file, variable, values.data()));
            Check(nc_close(file));
            file = -1;
        } catch (...) {
            if (file >= 0) {
                nc_close(file);
            }
            throw;
        }
    }

private:
    static void Check(int status)
    {
        if (status != NC_NOERR) {
            throw std::runtime_error("测试原格式文件生成失败：" + std::string(nc_strerror(status)));
        }
    }
    void Cleanup() noexcept
    {
        std::error_code error;
        std::filesystem::remove_all(m_root, error);
    }
    void Write(
        const std::filesystem::path& relative, const std::string& quantity, nc_type type, double startLatitude,
        std::size_t latitudeCount, bool sound
    ) const
    {
        const auto path = Path(relative);
        std::filesystem::create_directories(path.parent_path());
        int file = -1;
        Check(nc_create(path.c_str(), NC_CLOBBER, &file));
        try {
            const bool lower = quantity == "sp_array" || quantity == "elevation";
            const auto longitude = Axis(120.1, 81);
            const auto latitude = Axis(startLatitude, latitudeCount);
            const std::vector<double> depth{0.0, 10.0, 25.0, 50.0, 100.0, 200.0, 400.0, 700.0, 1000.0};
            std::vector<std::pair<int, const std::vector<double>*>> axes;
            const auto defineAxis = [&](const char* name, const std::vector<double>& values) {
                int dimension = -1;
                int variable = -1;
                Check(nc_def_dim(file, name, values.size(), &dimension));
                Check(nc_def_var(file, name, NC_DOUBLE, 1, &dimension, &variable));
                axes.emplace_back(variable, &values);
                return dimension;
            };
            const auto longitudeDimension = defineAxis(lower ? "lon" : "LON", longitude);
            const auto latitudeDimension = defineAxis(lower ? "lat" : "LAT", latitude);
            std::vector<int> dimensions;
            if (sound) {
                dimensions.push_back(defineAxis(lower ? "depth" : "DEPTH", depth));
            }
            dimensions.push_back(latitudeDimension);
            dimensions.push_back(longitudeDimension);
            int variable = -1;
            Check(nc_def_var(
                file, quantity.c_str(), type, static_cast<int>(dimensions.size()), dimensions.data(), &variable
            ));
            Check(nc_enddef(file));
            for (const auto& [id, values] : axes) {
                Check(nc_put_var_double(file, id, values->data()));
            }
            std::vector<double> values;
            const auto depthCount = sound ? depth.size() : 1;
            values.reserve(depthCount * latitudeCount * longitude.size());
            for (std::size_t layer = 0; layer < depthCount; ++layer) {
                for (std::size_t row = 0; row < latitudeCount; ++row) {
                    for (std::size_t column = 0; column < longitude.size(); ++column) {
                        values.push_back(Value(quantity, layer, row, column));
                    }
                }
            }
            Check(nc_put_var_double(file, variable, values.data()));
            Check(nc_close(file));
            file = -1;
        } catch (...) {
            if (file >= 0) {
                nc_close(file);
            }
            throw;
        }
    }
    static std::vector<double> Axis(double start, std::size_t count)
    {
        std::vector<double> values;
        values.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            values.push_back(start + 0.01 * static_cast<double>(index));
        }
        return values;
    }
    static double Value(const std::string& quantity, std::size_t layer, std::size_t row, std::size_t column)
    {
        const auto latitudeIndex = static_cast<double>(row);
        const auto longitudeIndex = static_cast<double>(column);
        if (quantity == "elevation") {
            return -250.0 - 3.0 * latitudeIndex - 2.0 * longitudeIndex;
        }
        if (quantity == "SSS") {
            return 1591.0 + latitudeIndex * 0.125 + longitudeIndex * 0.0625;
        }
        if (quantity == "ALPHA") {
            return 0.411 + latitudeIndex * 0.0001 + longitudeIndex * 0.00005;
        }
        if (quantity == "SD") {
            return 1.7 + latitudeIndex * 0.001 + longitudeIndex * 0.0005;
        }
        return 1470.25 + static_cast<double>(layer) * 2.0 + latitudeIndex * 0.125 + longitudeIndex * 0.0625;
    }
    std::filesystem::path m_root;
};
}  // namespace dcp::test

#endif  // DCP_TEST_PLUGINS_ACOUSTIC_NATIVE_ENVIRONMENT_FIXTURE_H
