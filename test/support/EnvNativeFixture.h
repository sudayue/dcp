#ifndef DCP_TEST_ENV_NATIVE_FIXTURE_H
#define DCP_TEST_ENV_NATIVE_FIXTURE_H

#include <array>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <netcdf.h>

#include "EnvironmentFixture.h"

namespace dcp::test {
/** @brief 独立原格式五资源夹具，不使用仓库data或ignored验证目录。 */
class EnvNativeFixture final
{
public:
    explicit EnvNativeFixture(bool missing = false, bool outsideMaterials = false)
        : m_root(std::filesystem::temp_directory_path() / ("dcp-native-" + GenerateUuidV4()))
    {
        std::filesystem::create_directories(m_root);
        const auto latitude = Axis(20.4, 21.2, 81);
        const auto longitude = Axis(120.1, 120.9, 81);
        const std::vector<double> depth{0.0, 10.0, 25.0, 50.0, 100.0, 200.0, 400.0, 700.0, 1000.0};
        Write(
            m_root / "GEBCO_2022.nc", "elevation", NC_SHORT, latitude, longitude, {}, false,
            [](std::size_t, std::size_t lat, std::size_t lon) { return -250.0 - 3.0 * lat - 2.0 * lon; }
        );
        for (const int month : {1, 12}) {
            const auto sound = [missing, month](std::size_t dep, std::size_t lat, std::size_t lon) {
                if (missing && dep == 0 && lon % 6 == 3) {
                    return std::numeric_limits<double>::quiet_NaN();
                }
                if (missing && dep == 2 && lon % 6 == 1) {
                    return -7.0;
                }
                return 1470.0 + month * 0.25 + dep * 2.0 + lat * 0.125 + lon * 0.0625;
            };
            Write(
                m_root / ("sp_" + std::to_string(month) + ".nc"), "sp_array", NC_DOUBLE, latitude, longitude, depth,
                false, sound
            );
            const std::string prefix = month == 1 ? "999901" : "999912";
            const auto materialLatitude = outsideMaterials ? Axis(18.4, 19.2, 81) : latitude;
            Write(
                m_root / "SedimetData/SSS" / (prefix + "99999999_GLOBAL_from101_HJ_SSS.nc"), "SSS", NC_FLOAT,
                materialLatitude, longitude, {}, true,
                [missing, month](std::size_t, std::size_t lat, std::size_t lon) {
                    return missing && lon % 6 == 3 ? std::numeric_limits<double>::quiet_NaN()
                                                   : 1590.0 + month + lat * 0.125 + lon * 0.0625;
                }
            );
            for (const auto frequency :
                 {50, 100, 200, 400, 500, 800, 1000, 1600, 2000, 3200, 5000, 6400, 10000, 12800}) {
                Write(
                    m_root / "SedimetData/SSA-Recalculate" /
                        (prefix + "99999999_GLOBAL_from101_HJ_SSA_freq" + std::to_string(frequency) + ".nc"),
                    "ALPHA", NC_FLOAT, materialLatitude, longitude, {}, true,
                    [missing, month, frequency](std::size_t, std::size_t lat, std::size_t lon) {
                        return missing && lon % 6 == 3
                                   ? std::numeric_limits<double>::quiet_NaN()
                                   : 0.4 + month * 0.01 + frequency * 0.000001 + lat * 0.0001 + lon * 0.00005;
                    }
                );
            }
        }
        Write(
            m_root / "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc", "SD", NC_FLOAT,
            outsideMaterials ? Axis(18.4, 19.2, 81) : latitude, longitude, {}, true,
            [missing](std::size_t, std::size_t lat, std::size_t lon) {
                return missing && lon % 6 == 3 ? std::numeric_limits<double>::quiet_NaN()
                                               : 1.7 + lat * 0.001 + lon * 0.0005;
            }
        );
        Write(
            m_root / "regional/99990199999999_SVEL.nc", "SVEL", NC_FLOAT, Axis(20.4, 20.8, 41), Axis(120.3, 120.7, 41),
            depth, true,
            [missing](std::size_t dep, std::size_t lat, std::size_t lon) {
                if (missing && dep == 0 && lon % 6 == 3) {
                    return std::numeric_limits<double>::quiet_NaN();
                }
                if (missing && dep == 2 && lon % 6 == 1) {
                    return -7.0;
                }
                return 1470.25 + dep * 2.0 + lat * 0.125 + lon * 0.0625;
            }
        );
        Write(
            m_root / "regional/99990199999999_SVEL_partial.nc", "SVEL", NC_FLOAT, Axis(20.8, 20.999, 21),
            Axis(120.3, 120.7, 41), depth, true,
            [](std::size_t dep, std::size_t lat, std::size_t lon) {
                return 1470.25 + dep * 2.0 + lat * 0.125 + lon * 0.0625;
            }
        );
    }
    ~EnvNativeFixture() { std::filesystem::remove_all(m_root); }
    const std::filesystem::path& Root() const noexcept { return m_root; }
    environment::SectionEnvironmentRequest Request(bool regional = false, bool partial = false) const
    {
        environment::SectionEnvironmentRequest request;
        request.resourceRoot = m_root.string();
        request.bathymetry.path = (m_root / "GEBCO_2022.nc").string();
        request.soundSpeed.path = (m_root / "sp_1.nc").string();
        request.longitude = 120.5;
        request.latitude = partial ? 20.98 : 20.5;
        request.queryRange = partial ? 5000.0 : 6000.0;
        request.bearings = {0.0, 90.0, 180.0, 270.0};
        if (regional) {
            request.soundSpeedLayout = environment::SoundSpeedLayout::kRegionalDepthLatLon;
            request.soundSpeed.path =
                (m_root / "regional" / (partial ? "99990199999999_SVEL_partial.nc" : "99990199999999_SVEL.nc"))
                    .string();
        }
        return request;
    }

private:
    static std::vector<double> Axis(double start, double end, std::size_t count)
    {
        std::vector<double> values;
        for (std::size_t index = 0; index < count; ++index) {
            values.push_back(start + (end - start) * index / static_cast<double>(count - 1));
        }
        return values;
    }
    static void Write(
        const std::filesystem::path& path, const char* variable, nc_type type, const std::vector<double>& latitude,
        const std::vector<double>& longitude, const std::vector<double>& depth, bool uppercase,
        const std::function<double(std::size_t, std::size_t, std::size_t)>& value
    )
    {
        std::filesystem::create_directories(path.parent_path());
        int file = -1;
        NcCheck(nc_create(path.c_str(), NC_CLOBBER | NC_64BIT_OFFSET, &file));
        try {
            std::vector<int> dimensions;
            std::vector<std::pair<int, const std::vector<double>*>> axes;
            const auto add = [&](const char* name, const std::vector<double>& values) {
                int dimension = -1;
                int axisVariable = -1;
                NcCheck(nc_def_dim(file, name, values.size(), &dimension));
                NcCheck(nc_def_var(file, name, NC_DOUBLE, 1, &dimension, &axisVariable));
                dimensions.push_back(dimension);
                axes.emplace_back(axisVariable, &values);
            };
            if (!depth.empty()) {
                add(uppercase ? "DEPTH" : "depth", depth);
            }
            add(uppercase ? "LAT" : "lat", latitude);
            add(uppercase ? "LON" : "lon", longitude);
            int output = -1;
            NcCheck(nc_def_var(file, variable, type, dimensions.size(), dimensions.data(), &output));
            NcCheck(nc_enddef(file));
            for (const auto& [axisVariable, values] : axes) {
                NcCheck(nc_put_var_double(file, axisVariable, values->data()));
            }
            std::vector<double> values;
            for (std::size_t dep = 0; dep < (depth.empty() ? 1U : depth.size()); ++dep) {
                for (std::size_t lat = 0; lat < latitude.size(); ++lat) {
                    for (std::size_t lon = 0; lon < longitude.size(); ++lon) {
                        values.push_back(value(dep, lat, lon));
                    }
                }
            }
            NcCheck(nc_put_var_double(file, output, values.data()));
            NcCheck(nc_close(file));
        } catch (...) {
            nc_close(file);
            throw;
        }
    }
    std::filesystem::path m_root;
};
}  // namespace dcp::test
#endif  // DCP_TEST_ENV_NATIVE_FIXTURE_H
