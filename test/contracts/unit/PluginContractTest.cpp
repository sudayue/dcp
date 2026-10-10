#include <cstdint>
#include <string>

#include <gtest/gtest.h>

#include "contracts/DataReference.h"
#include "contracts/PluginContract.h"

namespace dcp {
namespace {
TEST(PluginContractTest, ReleaseAndSelectionUseCanonicalIdentity)
{
    const PluginRelease release{"test.plugin", "1.0", std::string(64, 'a')};
    EXPECT_FALSE(ValidatePluginRelease(release));
    const PluginSelection selected{release, "solve", {"test.input", 1}};
    auto changed = selected;
    changed.release.packageDigest = std::string(64, 'b');
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.input.version = 2;
    EXPECT_NE(changed, selected);
}
TEST(PluginContractTest, ReferenceFormatDoesNotImposeStorageQuota)
{
    data::DataReference reference{
        "11111111-1111-4111-8111-111111111111",
        "22222222-2222-4222-8222-222222222222",
        "33333333-3333-4333-8333-333333333333",
        {"test.data", 1, execution_contract::PayloadEncoding::kProtobuf},
        1024ULL * 1024 * 1024 + 1,
        std::string(64, 'a')
    };
    EXPECT_FALSE(data::ValidateReference(reference));
    reference.schema.version = 0;
    EXPECT_TRUE(data::ValidateReference(reference));
}
}  // namespace
}  // namespace dcp
