#include <algorithm>
#include <cmath>
#include <utility>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"

namespace dcp::acoustic {
namespace {
TEST(AcousticPublicHeaderTest, OwnedPhysicalValuesAndSolverUseOnlyPublicApi)
{
    SectionInput input;
    input.frequency = 1000.0;
    input.sourceDepth = 100.0;
    input.grid.startRange = 0.0;
    input.grid.endRange = 1000.0;
    input.grid.rangeCount = 5;
    input.grid.startDepth = 0.0;
    input.grid.endDepth = 900.0;
    input.grid.depthCount = 10;
    input.solver.boxRange = 1100.0;
    input.solver.boxDepth = 1200.0;
    input.medium.soundSpeed.depth = {0.0, 2000.0};
    input.medium.soundSpeed.speed = {1500.0, 1500.0};
    input.medium.bathymetry.waterDepth = {1000.0};
    BottomMaterial material;
    material.compressionalSpeed = 1600.0;
    material.compressionalAttenuation = 0.5;
    material.density = 1.8;
    input.medium.bottomMaterials.push_back(material);

    const auto* ownedStorage = input.medium.soundSpeed.speed.data();
    auto consumed = std::move(input);
    EXPECT_EQ(consumed.medium.soundSpeed.speed.data(), ownedStorage);
    auto contract = InputContract::Check(consumed);
    ASSERT_TRUE(std::holds_alternative<InputContract>(contract));
    EXPECT_EQ(std::get<InputContract>(contract).step, 90.0);

    auto solved = TlSolver::Solve(std::move(consumed));
    ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
    const auto& field = std::get<SectionField>(solved);
    EXPECT_EQ(field.tl.size(), 50U);
    EXPECT_TRUE(InputContract::MatchesAxis(field.range, 0.0, 1000.0, 5));
    EXPECT_TRUE(InputContract::MatchesAxis(field.depth, 0.0, 900.0, 10));
    EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return std::isfinite(value); }));
}
}  // namespace
}  // namespace dcp::acoustic
