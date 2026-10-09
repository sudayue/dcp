#include <stdexcept>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic/Preparation/AcousticDataCatalog.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace dcp::acoustic {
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
}  // namespace
}  // namespace dcp::acoustic
