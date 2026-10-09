#ifndef DCP_TEST_ENVIRONMENT_FIXTURE_H
#define DCP_TEST_ENVIRONMENT_FIXTURE_H

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <netcdf.h>

#include "environment/EnvironmentReader.h"
#include "infra/identity/Uuid.h"

namespace dcp::test {
using environment::DatasetLayout;
using environment::DatasetSelection;
using environment::DatasetSpec;
using environment::MakeDatasetSpec;
enum class FixtureGrid
{
    kGlobal,
    kAcoustic
};

inline void NcCheck(int status)
{
    if (status != NC_NOERR) {
        throw std::runtime_error(nc_strerror(status));
    }
}
class NetcdfFixture
{
public:
    explicit NetcdfFixture(
        DatasetLayout layout, double shift = 0.0, bool descending = false, FixtureGrid grid = FixtureGrid::kGlobal,
        std::size_t timeCount = 1
    )
        : m_path(std::filesystem::temp_directory_path() / ("dcp-env-" + dcp::GenerateUuidV4() + ".nc"))
        , m_layout(layout)
    {
        try {
            NcCheck(nc_create(m_path.c_str(), NC_NETCDF4 | NC_CLOBBER, &m_file));
            const std::vector<double> longitude = grid == FixtureGrid::kGlobal
                                                      ? std::vector<double>{0.0, 90.0, 180.0, 270.0}
                                                      : std::vector<double>{149.5, 150.0, 150.5};
            std::vector<double> latitude{-1.0, 0.0, 1.0};
            if (grid == FixtureGrid::kAcoustic) {
                latitude = std::vector<double>{29.5, 30.0, 30.5};
            } else if (descending) {
                std::reverse(latitude.begin(), latitude.end());
            }
            const bool timed = layout == DatasetLayout::kWoaTemperature || layout == DatasetLayout::kWoaSalinity;
            std::vector<double> depth{0.0, 100.0, 200.0, 500.0, 6600.0};
            if (grid == FixtureGrid::kGlobal) {
                depth.resize(timed ? 102 : 3);
                for (std::size_t index = 0; index < depth.size(); ++index) {
                    depth[index] = static_cast<double>(index) * 10.0;
                }
            }
            const auto depthCount = depth.size();
            const auto longitudeVariable = Axis("lon", longitude.size());
            const auto latitudeVariable = Axis("lat", latitude.size());
            const auto depthVariable = Axis("depth", depth.size());
            const auto timeVariable = Axis("time", timeCount);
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
            NcCheck(nc_def_var(
                m_file, variable.c_str(), NC_SHORT, static_cast<int>(dimensions.size()), dimensions.data(),
                &valuesVariable
            ));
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
            std::vector<double> times(timeCount);
            for (std::size_t index = 0; index < timeCount; ++index) {
                times[index] = static_cast<double>(index);
            }
            NcCheck(nc_put_var_double(m_file, timeVariable, times.data()));
            std::size_t count = longitude.size() * latitude.size();
            if (layout != DatasetLayout::kGebco) {
                count *= depthCount;
            }
            if (timed) {
                count *= timeCount;
            }
            std::vector<short> values(count, layout == DatasetLayout::kDirectSoundSpeed ? 1000 : 20);
            if (timed) {
                const auto columns = longitude.size() * latitude.size();
                for (std::size_t depthIndex = 0; depthIndex < depthCount; ++depthIndex) {
                    for (std::size_t timeIndex = 0; timeIndex < timeCount; ++timeIndex) {
                        const auto begin = values.begin() +
                                           static_cast<std::ptrdiff_t>((depthIndex * timeCount + timeIndex) * columns);
                        std::fill_n(begin, columns, static_cast<short>(20 + 20 * timeIndex));
                    }
                }
            }
            if (layout == DatasetLayout::kGebco) {
                std::fill(values.begin(), values.end(), -2000);
            }
            if (layout == DatasetLayout::kDirectSoundSpeed && grid == FixtureGrid::kGlobal) {
                // lat,depth,lon 顺序：在 lat=0、lon=0 的中间深度放入缺测。
                values[(1 * depthCount + 1) * 4] = fill;
            }
            NcCheck(nc_put_var_short(m_file, valuesVariable, values.data()));
            NcCheck(nc_close(m_file));
            m_file = -1;
        } catch (...) {
            Cleanup();
            throw;
        }
    }
    ~NetcdfFixture() { Cleanup(); }
    NetcdfFixture(const NetcdfFixture&) = delete;
    NetcdfFixture& operator=(const NetcdfFixture&) = delete;
    DatasetSpec Spec() const
    {
        DatasetSelection options;
        options.path = m_path.string();
        options.datasetId = "合成环境";
        return std::get<DatasetSpec>(MakeDatasetSpec(m_layout, std::move(options)));
    }
    const std::filesystem::path& Path() const { return m_path; }

private:
    void Cleanup() noexcept
    {
        if (m_file >= 0) {
            nc_close(m_file);
        }
        std::error_code error;
        std::filesystem::remove(m_path, error);
    }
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

}  // namespace dcp::test
#endif  // DCP_TEST_ENVIRONMENT_FIXTURE_H
