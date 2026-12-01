#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "contracts/PluginVersion.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace dcp {
namespace {
PluginAdvertisement MakeDescriptor()
{
    PluginAdvertisement value;
    value.contract = {{"model.fast_tl", "1.5"}, {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}}};
    value.displayName = "外部声场模型";
    value.publishedLimits = {8, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    return value;
}

TEST(PluginContractTest, BinaryIsAnExplicitSupportedPayloadEncoding)
{
    EXPECT_FALSE(ValidatePayloadEncoding(PayloadEncoding::kBinary));
    PluginContract contract{{"test.binary", "1.0"}, {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kBinary}}};
    EXPECT_FALSE(contract.Validate());
}

TEST(PluginContractTest, ReleaseAndSelectionUseCanonicalIdentity)
{
    const PluginRelease release{"test.plugin", "1.0"};
    EXPECT_FALSE(ValidatePluginRelease(release));
    const PluginSelection selected{release, "solve"};
    auto changed = selected;
    changed.release.version += "+other";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.operation = "other";
    EXPECT_NE(changed, selected);
}

TEST(PluginContractTest, RegistrationRequiresBoundedNamesWithoutACommonCharacterGrammar)
{
    for (const auto* name : {"DCP.Model", "2model", "模型", "Solve Section"}) {
        EXPECT_FALSE(ValidatePluginRelease({name, "1.0"}));
        auto contract = MakeDescriptor().contract;
        contract.operations.front().name = name;
        EXPECT_FALSE(contract.Validate());
    }
    for (const auto& name : {std::string{}, std::string(kMaxPluginIdBytes + 1, 'a')}) {
        EXPECT_TRUE(ValidatePluginRelease({name, "1.0"}));
        auto contract = MakeDescriptor().contract;
        contract.operations.front().name = name;
        EXPECT_TRUE(contract.Validate());
    }
}

TEST(PluginContractTest, PureContractDoesNotDependOnDisplayOrDeploymentProfile)
{
    auto publication = MakeDescriptor();
    const auto original = publication.contract;
    publication.displayName.clear();
    publication.publishedLimits = {};
    EXPECT_EQ(publication.contract, original);
    EXPECT_FALSE(publication.contract.Validate());
    EXPECT_TRUE(publication.publishedLimits.Validate());
    EXPECT_TRUE(publication.Validate());
}

TEST(PluginContractTest, ValidatesOperationsAtTheBoundary)
{
    auto contract = MakeDescriptor().contract;
    EXPECT_FALSE(contract.Validate());
    contract.operations.push_back(contract.operations.front());
    EXPECT_TRUE(contract.Validate());
    contract.operations.pop_back();
    contract.operations.front().inputEncoding = PayloadEncoding::kUnspecified;
    EXPECT_TRUE(contract.Validate());
    contract.operations.front().inputEncoding = PayloadEncoding::kJson;
    // 未知枚举来自外部边界，不能转成一种合法编码。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    contract.operations.front().outputEncoding = static_cast<PayloadEncoding>(77);
    EXPECT_TRUE(contract.Validate());
}

TEST(PluginContractTest, PublishedLimitsDistinguishDisabledQueueFromInvalidByteBudget)
{
    auto limits = MakeDescriptor().publishedLimits;
    EXPECT_FALSE(limits.Validate());
    limits.maxQueuedTasks = 0;
    EXPECT_FALSE(limits.Validate());
    limits.maxQueuedInputBytes = 0;
    EXPECT_FALSE(limits.Validate());
    limits.maxQueuedTasks = 1;
    EXPECT_TRUE(limits.Validate());
    limits = MakeDescriptor().publishedLimits;
    limits.maxActiveExecutions = 0;
    EXPECT_TRUE(limits.Validate());
    limits = MakeDescriptor().publishedLimits;
    limits.maxInputBytes = 0;
    EXPECT_TRUE(limits.Validate());
    limits = MakeDescriptor().publishedLimits;
    limits.maxResultBytes = 0;
    EXPECT_TRUE(limits.Validate());
}

TEST(PluginContractTest, ReleaseAndOperationBoundariesCountBytes)
{
    for (const auto size : {kMaxPluginIdBytes - 1, kMaxPluginIdBytes}) {
        EXPECT_FALSE(ValidatePluginRelease({std::string(size, 'p'), "1.0"}));
    }
    EXPECT_TRUE(ValidatePluginRelease({std::string(kMaxPluginIdBytes + 1, 'p'), "1.0"}));
    for (const auto size : {kMaxPluginOperationNameBytes - 1, kMaxPluginOperationNameBytes}) {
        auto contract = MakeDescriptor().contract;
        contract.operations.front().name.assign(size, 'o');
        EXPECT_FALSE(contract.Validate());
    }
    auto contract = MakeDescriptor().contract;
    contract.operations.front().name.assign(kMaxPluginOperationNameBytes + 1, 'o');
    EXPECT_TRUE(contract.Validate());
    const std::string maximumVersion = "1+" + std::string(kMaxPluginVersionBytes - 2, 'b');
    EXPECT_FALSE(ValidatePluginRelease({"test.plugin", maximumVersion}));
    EXPECT_TRUE(ValidatePluginRelease({"test.plugin", maximumVersion + "b"}));
    std::string multibyte;
    for (std::size_t index = 0; index < 42; ++index) {
        multibyte += "中";
    }
    multibyte += "ab";
    ASSERT_EQ(multibyte.size(), kMaxPluginIdBytes);
    EXPECT_FALSE(ValidatePluginRelease({multibyte, "1.0"}));
    EXPECT_TRUE(ValidatePluginRelease({multibyte + "c", "1.0"}));
    contract.operations.front().name = multibyte;
    EXPECT_FALSE(contract.Validate());
    contract.operations.front().name += "c";
    EXPECT_TRUE(contract.Validate());
}

TEST(PluginContractTest, DisplayNameIsOptionalAndDoesNotChangeReleaseSelection)
{
    const auto original = MakeDescriptor();
    auto publication = original;
    const PluginSelection selected{original.contract.release, original.contract.operations.front().name};
    std::string maximum;
    for (std::size_t index = 0; index < 170; ++index) {
        maximum += "中";
    }
    maximum += "ab";
    ASSERT_EQ(maximum.size(), kMaxPluginDisplayNameBytes);
    for (const auto& name : {std::string{}, std::string(" 前后空格 "), std::string("\0\n\r\x1b\x7f", 5), maximum}) {
        publication.displayName = name;
        const auto advertisement = test::AdvertisePublication(publication);
        EXPECT_FALSE(advertisement.Validate());
        EXPECT_EQ(advertisement.contract, original.contract);
        EXPECT_TRUE(advertisement.Supports(selected, 0));
    }
    publication.displayName = maximum + "c";
    EXPECT_TRUE(test::AdvertisePublication(publication).Validate());
}

TEST(PluginContractTest, OperationCountLimitPreservesUniqueContracts)
{
    auto contract = MakeDescriptor().contract;
    contract.operations.clear();
    EXPECT_TRUE(contract.Validate());
    for (std::size_t index = 0; index < kMaxPluginOperationCount + 1; ++index) {
        contract.operations.push_back(
            {"operation." + std::to_string(index), PayloadEncoding::kJson, PayloadEncoding::kJson}
        );
        if (contract.operations.size() >= kMaxPluginOperationCount - 1) {
            EXPECT_EQ(contract.Validate().has_value(), contract.operations.size() > kMaxPluginOperationCount);
        }
    }
}

TEST(PluginContractTest, SelectsOnlyExactReleaseAndSupportedOperation)
{
    const auto contract = MakeDescriptor().contract;
    PluginSelection selected{contract.release, "model.invoke"};
    EXPECT_TRUE(MatchesPluginSelection(contract, selected));
    selected.release.version = "2.0";
    EXPECT_FALSE(MatchesPluginSelection(contract, selected));
    selected.release.version = contract.release.version;
    selected.operation = "missing";
    EXPECT_FALSE(MatchesPluginSelection(contract, selected));
}

TEST(PluginContractTest, InputSelectionPreservesTheInstancesFixedResultLimit)
{
    auto advertisement = test::AdvertisePublication(MakeDescriptor());
    auto& configured = advertisement.enabledOperations.front();
    configured.maxInputBytes = 16;
    configured.maxResultBytes = 32;
    advertisement.maxActiveExecutions = 2;
    ASSERT_FALSE(advertisement.Validate());
    EXPECT_EQ(advertisement.publishedLimits.maxActiveExecutions, 8U);
    const PluginSelection selected{advertisement.contract.release, "model.invoke"};
    EXPECT_TRUE(advertisement.Supports(selected, 16));
    EXPECT_TRUE(advertisement.AllowsOperation("model.invoke", 16));
    EXPECT_FALSE(advertisement.Supports(selected, 17));
    EXPECT_FALSE(advertisement.AllowsOperation("model.invoke", 17));
    const auto* fixed = advertisement.FindOperation("model.invoke");
    ASSERT_EQ(fixed, &configured);
    EXPECT_EQ(fixed->maxResultBytes, 32U);
    EXPECT_EQ(advertisement.FindOperation("missing"), nullptr);
}

TEST(PluginContractTest, AdmissionDistinguishesInputCapacityDisabledOperationAndRelease)
{
    auto advertisement = MakeDescriptor();
    advertisement.contract.operations.push_back({"model.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    advertisement = test::EnableAllOperations(std::move(advertisement));
    advertisement.enabledOperations = {{advertisement.contract.operations.front(), 16, 32}};
    PluginSelection selected{advertisement.contract.release, "model.invoke"};
    EXPECT_TRUE(std::holds_alternative<const EnabledOperation*>(advertisement.CheckCapabilities(selected, 16)));
    EXPECT_EQ(
        std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities(selected, 17)),
        PluginCapabilityFailure::kInputTooLarge
    );
    selected.operation = "model.other";
    EXPECT_EQ(
        std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities(selected, 1)),
        PluginCapabilityFailure::kOperationDisabled
    );
    selected.release.version = "2.0";
    EXPECT_EQ(
        std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities(selected, 1)),
        PluginCapabilityFailure::kContractNotFound
    );
}

TEST(PluginContractTest, EnabledOperationMustCarryTheExactPublishedContract)
{
    const auto original = test::AdvertisePublication(MakeDescriptor());
    auto advertisement = original;
    advertisement.enabledOperations.front().operation.inputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_TRUE(advertisement.Validate());
    advertisement = original;
    advertisement.enabledOperations.front().operation.outputEncoding = PayloadEncoding::kBinary;
    advertisement.enabledOperations.front().operation.outputEncodings = {PayloadEncoding::kBinary};
    EXPECT_TRUE(advertisement.Validate());
    advertisement = original;
    advertisement.enabledOperations.front().maxInputBytes = advertisement.publishedLimits.maxInputBytes + 1;
    EXPECT_TRUE(advertisement.Validate());
    advertisement = original;
    advertisement.enabledOperations.push_back(advertisement.enabledOperations.front());
    EXPECT_TRUE(advertisement.Validate());
}

TEST(PluginContractTest, CapabilityChecksPreserveFailuresForBoundedAndReorderedOperations)
{
    for (const auto operationCount : {1U, 64U}) {
        SCOPED_TRACE(operationCount);
        auto publication = MakeDescriptor();
        publication.contract.operations.clear();
        for (std::size_t index = 0; index < operationCount; ++index) {
            publication.contract.operations.push_back(
                {"operation." + std::to_string(index), PayloadEncoding::kJson, PayloadEncoding::kBinary}
            );
        }
        auto advertisement = test::AdvertisePublication(publication);
        std::reverse(advertisement.enabledOperations.begin(), advertisement.enabledOperations.end());
        ASSERT_FALSE(advertisement.Validate());
        const PluginSelection selected{advertisement.contract.release, "operation.0"};
        const auto maximumInput = advertisement.enabledOperations.back().maxInputBytes;
        const auto matched = advertisement.CheckCapabilities(selected, maximumInput);
        ASSERT_TRUE(std::holds_alternative<const EnabledOperation*>(matched));
        EXPECT_EQ(std::get<const EnabledOperation*>(matched), &advertisement.enabledOperations.back());
        EXPECT_EQ(
            std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities(selected, maximumInput + 1)),
            PluginCapabilityFailure::kInputTooLarge
        );
        EXPECT_EQ(
            std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities({selected.release, "missing"}, 0)),
            PluginCapabilityFailure::kContractNotFound
        );
        auto otherRelease = selected;
        otherRelease.release.version = "99.0";
        EXPECT_EQ(
            std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities(otherRelease, 0)),
            PluginCapabilityFailure::kContractNotFound
        );
        if (operationCount > 1) {
            advertisement.enabledOperations.pop_back();
            ASSERT_FALSE(advertisement.Validate());
            EXPECT_EQ(
                std::get<PluginCapabilityFailure>(advertisement.CheckCapabilities(selected, 0)),
                PluginCapabilityFailure::kOperationDisabled
            );
            advertisement.enabledOperations.back() = advertisement.enabledOperations.front();
            EXPECT_TRUE(advertisement.Validate());
        }
        advertisement = test::AdvertisePublication(publication);
        advertisement.enabledOperations.back().maxInputBytes = 0;
        EXPECT_TRUE(advertisement.Validate());
        advertisement = test::AdvertisePublication(publication);
        advertisement.enabledOperations.back().maxResultBytes = advertisement.publishedLimits.maxResultBytes + 1;
        EXPECT_TRUE(advertisement.Validate());
    }
}

TEST(PluginContractTest, FullInstanceAdvertisementsIncludeProfileAndOrderedEnabledOperations)
{
    auto publication = MakeDescriptor();
    publication.contract.operations.push_back({"model.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    const PluginInstanceAdvertisement original{
        "instance", "127.0.0.1:20000", "原实例", test::AdvertisePublication(publication)
    };
    auto changed = original;
    changed.instanceName = "更名实例";
    EXPECT_NE(changed, original);
    changed = original;
    ++changed.advertisement.publishedLimits.maxActiveExecutions;
    EXPECT_EQ(changed.advertisement.contract, original.advertisement.contract);
    EXPECT_NE(changed, original);
    changed = original;
    std::swap(changed.advertisement.enabledOperations.front(), changed.advertisement.enabledOperations.back());
    EXPECT_NE(changed, original);
    changed = original;
    ++changed.advertisement.maxLiveSessions;
    EXPECT_NE(changed, original);
}
}  // namespace
TEST(PluginContractTest, ModelCombinationIsNormalizedAndTypesRemainDistinct)
{
    const auto first = MakeModelPluginId("PROPOGATION", "001");
    const auto second = MakeModelPluginId("propogation", "1");
    const auto other = MakeModelPluginId("OTHER_TYPE", "1");
    if (!first) {
        FAIL() << "合法组合身份解析失败";
        return;
    }
    EXPECT_EQ(first, second);
    EXPECT_NE(first, other);
    EXPECT_EQ(first.value(), "model.propogation.1");
    EXPECT_FALSE(MakeModelPluginId("TYPE", "0"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "-1"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "1.0"));
}

TEST(PluginContractTest, ModelIdentityChecksNormalizedLengthBeforeConstruction)
{
    const std::string type(120, 'T');
    const auto maximum = MakeModelPluginId(type, "0001");
    if (!maximum) {
        FAIL() << "归一化后恰好 128 字节的 Model 身份必须合法";
        return;
    }
    EXPECT_EQ(*maximum, "model." + std::string(120, 't') + ".1");
    EXPECT_EQ(maximum->size(), 128U);
    EXPECT_FALSE(MakeModelPluginId(type + "T", "0001"));
    EXPECT_FALSE(MakeModelPluginId(std::string(129, 'T'), "1"));
    const std::string paddedId = std::string(127, '0') + "1";
    EXPECT_EQ(MakeModelPluginId("TYPE", paddedId), "model.type.1");
    EXPECT_FALSE(MakeModelPluginId("TYPE", "0" + paddedId));
    EXPECT_FALSE(MakeModelPluginId("TYPE", std::string(128, '0')));
    EXPECT_FALSE(MakeModelPluginId("", "1"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", ""));
}
}  // namespace dcp

namespace dcp {
namespace {
TEST(PluginContractTest, CborIsExplicitAndAllFourOutputEncodingsAreSupported)
{
    EXPECT_FALSE(ValidatePayloadEncoding(PayloadEncoding::kCbor));
    const PluginOperation operation{
        "calculate",
        PayloadEncoding::kJson,
        PayloadEncoding::kCbor,
        {PayloadEncoding::kJson, PayloadEncoding::kProtobuf, PayloadEncoding::kBinary, PayloadEncoding::kCbor}
    };
    PluginContract contract{{"test.cbor", "2.0.0"}, {operation}};
    EXPECT_FALSE(contract.Validate());
    EXPECT_EQ(ResolveOutputEncoding(operation), PayloadEncoding::kCbor);
    for (const auto encoding : operation.outputEncodings) {
        EXPECT_EQ(ResolveOutputEncoding(operation, encoding), encoding);
    }
}

TEST(PluginContractTest, OutputCapabilitiesHaveOneDefaultAndRejectInvalidSets)
{
    const PluginOperation first{
        "calculate",
        PayloadEncoding::kJson,
        PayloadEncoding::kBinary,
        {PayloadEncoding::kBinary, PayloadEncoding::kJson}
    };
    const PluginOperation canonical{
        "calculate",
        PayloadEncoding::kJson,
        PayloadEncoding::kBinary,
        {PayloadEncoding::kJson, PayloadEncoding::kBinary}
    };
    EXPECT_EQ(first, canonical);
    PluginContract contract{{"test.outputs", "1.0"}, {first}};
    ASSERT_FALSE(contract.Validate());
    EXPECT_EQ(ResolveOutputEncoding(first), PayloadEncoding::kBinary);
    EXPECT_EQ(ResolveOutputEncoding(first, PayloadEncoding::kJson), PayloadEncoding::kJson);
    EXPECT_FALSE(ResolveOutputEncoding(first, PayloadEncoding::kProtobuf));
    auto& operation = contract.operations.front();
    operation.outputEncodings.clear();
    EXPECT_TRUE(contract.Validate());
    operation.outputEncodings = {PayloadEncoding::kJson};
    EXPECT_TRUE(contract.Validate());
    operation.outputEncodings = {PayloadEncoding::kBinary, PayloadEncoding::kBinary};
    EXPECT_TRUE(contract.Validate());
    operation.outputEncodings = {PayloadEncoding::kUnspecified, PayloadEncoding::kBinary};
    EXPECT_TRUE(contract.Validate());
    const PluginOperation model{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson};
    EXPECT_EQ(model.outputEncodings, std::vector{PayloadEncoding::kJson});
    EXPECT_EQ(ResolveOutputEncoding(model), PayloadEncoding::kJson);
}
}  // namespace
}  // namespace dcp
