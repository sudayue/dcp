#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "application/AcousticConfiguration.h"
#include "calculation/AcousticDataCatalog.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace dcp::acoustic_plugin {
using namespace dcp::acoustic;
namespace {
TEST(AcousticDataCatalogTest, ResolvesReadonlyServerPathsAndRejectsWrongDatasetKinds)
{
    test::AcousticEnvironmentFixture fixture;
    const auto options = fixture.Options();
    auto sound = environment::MakeDatasetSpec(environment::DatasetLayout::kDirectSoundSpeed, options.soundSpeed);
    auto bottom = environment::MakeDatasetSpec(environment::DatasetLayout::kGebco, options.bathymetry);
    ASSERT_TRUE(std::holds_alternative<environment::DatasetSpec>(sound));
    ASSERT_TRUE(std::holds_alternative<environment::DatasetSpec>(bottom));
    AcousticDataCatalog catalog({std::get<environment::DatasetSpec>(sound), std::get<environment::DatasetSpec>(bottom)}
    );
    CalculationRequest request;
    request.soundSpeed = {options.soundSpeed.datasetId, 0};
    request.bathymetry = {options.bathymetry.datasetId, 0};
    request.bottomMaterials = options.bottomMaterials;
    const auto resolved = catalog.Resolve(request);
    ASSERT_TRUE(std::holds_alternative<EnvironmentOptions>(resolved));
    EXPECT_EQ(std::get<EnvironmentOptions>(resolved).soundSpeed.path, options.soundSpeed.path);
    request.soundSpeed.datasetId = options.bathymetry.datasetId;
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(catalog.Resolve(request)));
    EXPECT_THROW(
        AcousticDataCatalog({std::get<environment::DatasetSpec>(sound), std::get<environment::DatasetSpec>(sound)}),
        std::invalid_argument
    );
}
TEST(AcousticDataCatalogTest, NativeSelectionKeepsServerMonthResourcesAndRejectsRecordIndexOrMixedLayouts)
{
    NativeDatasetRegistration sound;
    sound.selection.datasetId = "regional";
    sound.selection.path = "/server/region.nc";
    sound.kind = NativeDatasetKind::kRegionalSoundSpeed;
    sound.resources.resourceRoot = "/server/Data";
    sound.resources.calendarMonth = 12;
    NativeDatasetRegistration bottom;
    bottom.selection.datasetId = "native-bottom";
    bottom.selection.path = "/server/gebco.nc";
    bottom.kind = NativeDatasetKind::kBathymetry;
    test::AcousticEnvironmentFixture fixture;
    auto genericBottom = environment::MakeDatasetSpec(environment::DatasetLayout::kGebco, fixture.Options().bathymetry);
    ASSERT_TRUE(std::holds_alternative<environment::DatasetSpec>(genericBottom));
    AcousticDataCatalog catalog({std::get<environment::DatasetSpec>(genericBottom)}, {sound, bottom});
    CalculationRequest request;
    request.soundSpeed = {"regional", 0};
    request.bathymetry = {"native-bottom", 0};
    const auto resolved = catalog.Resolve(request);
    ASSERT_TRUE(std::holds_alternative<EnvironmentOptions>(resolved));
    const auto& options = std::get<EnvironmentOptions>(resolved);
    if (!options.nativeResources) {
        FAIL() << "原格式声速登记没有交付服务器月份和资源目录";
    }
    EXPECT_EQ(options.nativeResources->calendarMonth, 12U);
    EXPECT_EQ(options.nativeResources->resourceRoot, "/server/Data");
    EXPECT_EQ(options.nativeResources->soundSpeedLayout, environment::SoundSpeedLayout::kRegionalDepthLatLon);
    EXPECT_EQ(options.soundSpeed.path, sound.selection.path);
    EXPECT_EQ(options.bathymetry.path, bottom.selection.path);
    request.soundSpeed.timeIndex = 11;
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(catalog.Resolve(request)));
    request.soundSpeed.timeIndex = 0;
    request.bathymetry.timeIndex = 1;
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(catalog.Resolve(request)));
    request.bathymetry = {fixture.Options().bathymetry.datasetId, 0};
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(catalog.Resolve(request)));
}

class NativeCatalogConfigurationTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp_native_catalog_" + GenerateUuidV4());
        std::filesystem::create_directories(m_directory);
    }
    void TearDown() override { std::filesystem::remove_all(m_directory); }
    AcousticDataCatalog Read(const std::string& extra = "", const std::string& month = "12") const
    {
        const auto path = m_directory / "config.yaml";
        std::ofstream output(path);
        output << "datasets:\n"
                  "  - dataset_id: sound\n"
                  "    path: regional/SVEL.nc\n"
                  "    layout: RegionalSoundSpeed\n"
                  "    resource_root: Data\n"
                  "    calendar_month: "
               << month << '\n'
               << extra
               << "  - dataset_id: bottom\n"
                  "    path: GEBCO_2022.nc\n"
                  "    layout: GebcoElevation\n";
        output.close();
        return plugin::ReadAcousticDataCatalog(YamlReader(path), path);
    }
    std::filesystem::path m_directory;
};
TEST_F(NativeCatalogConfigurationTest, ResolvesServerRelativePathsAndRejectsVariableOverridesAndInvalidMonth)
{
    auto catalog = Read();
    CalculationRequest request;
    request.soundSpeed = {"sound", 0};
    request.bathymetry = {"bottom", 0};
    auto resolved = catalog.Resolve(request);
    ASSERT_TRUE(std::holds_alternative<EnvironmentOptions>(resolved));
    const auto& options = std::get<EnvironmentOptions>(resolved);
    EXPECT_EQ(options.soundSpeed.path, (m_directory / "regional/SVEL.nc").string());
    EXPECT_EQ(options.bathymetry.path, (m_directory / "GEBCO_2022.nc").string());
    if (!options.nativeResources) {
        FAIL() << "原格式配置没有交付规范化服务器资源";
    }
    EXPECT_EQ(options.nativeResources->resourceRoot, (m_directory / "Data").string());
    EXPECT_EQ(options.nativeResources->calendarMonth, 12U);
    EXPECT_THROW(Read("    value_variable: other\n"), std::invalid_argument);
    EXPECT_THROW(Read("", "0"), std::invalid_argument);
    EXPECT_THROW(Read("", "13"), std::invalid_argument);
    EXPECT_THROW(Read("", "1.0"), std::invalid_argument);
}
}  // namespace
}  // namespace dcp::acoustic_plugin
