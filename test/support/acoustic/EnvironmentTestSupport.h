#ifndef DCP_TEST_SUPPORT_ACOUSTIC_ENVIRONMENT_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_ACOUSTIC_ENVIRONMENT_TEST_SUPPORT_H

#include "calculation/EnvironmentOptions.h"
#include "support/EnvironmentFixture.h"

namespace dcp::test {
/** @brief 拥有一对小型环境文件；Options 返回的路径仅在夹具存活期间有效。 */
class AcousticEnvironmentFixture
{
public:
    AcousticEnvironmentFixture()
        : m_sound(DatasetLayout::kDirectSoundSpeed, 0.0, false, FixtureGrid::kAcoustic)
        , m_bottom(DatasetLayout::kGebco, 0.0, false, FixtureGrid::kAcoustic)
    {
    }
    acoustic_plugin::EnvironmentOptions Options() const
    {
        acoustic_plugin::EnvironmentOptions options;
        options.soundSpeed.path = m_sound.Path().string();
        options.soundSpeed.datasetId = "synthetic-sound";
        options.bathymetry.path = m_bottom.Path().string();
        options.bathymetry.datasetId = "synthetic-bottom";
        options.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}};
        return options;
    }

private:
    NetcdfFixture m_sound;
    NetcdfFixture m_bottom;
};
}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_ACOUSTIC_ENVIRONMENT_TEST_SUPPORT_H
