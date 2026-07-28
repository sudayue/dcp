#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "plugins/ModelHost/RegistrationHelper.h"

namespace {

dcp::ModelRegistrationInput ValidRegistrationInput()
{
    dcp::ModelRegistrationInput input;
    input.pluginId = 7;
    input.modelName = "known_model";
    input.runtimeVersion = "1.1";
    input.metadataDigest = "0123456789abcdef0123456789abcdef";
    input.modelInfoJson = R"({"name":"known_model"})";
    input.algorithms = {"PROPOGATION_TL"};
    input.workerEndpoint = "127.0.0.1:8720";
    input.instanceId = "instance-1";
    input.advertisedEndpoint = "127.0.0.1:8721";
    return input;
}

TEST(RegistrationHelperTest, BuildRegistrationFromStructuredInput)
{
    const dcp::RegistrationPreparationResult result = dcp::PrepareRegistration(ValidRegistrationInput());

    ASSERT_TRUE(result.IsPrepared());
    const auto& request = result.context->registrationRequest;
    EXPECT_EQ(request.route_key(), "model/7");
    EXPECT_EQ(request.instance_id(), "instance-1");
    EXPECT_EQ(request.rpc_endpoint(), "127.0.0.1:8721");
    EXPECT_EQ(request.plugin_version(), "1.1");
    EXPECT_EQ(request.compatibility_metadata().catalog_id(), 7);
    ASSERT_EQ(request.compatibility_metadata().algorithms_size(), 1);
    EXPECT_EQ(request.compatibility_metadata().algorithms(0), "PROPOGATION_TL");
}

TEST(RegistrationHelperTest, KeepMissingWorkerTargetDistinctFromInvalidInput)
{
    dcp::ModelRegistrationInput input = ValidRegistrationInput();
    input.workerEndpoint.clear();

    const dcp::RegistrationPreparationResult result = dcp::PrepareRegistration(input);

    EXPECT_EQ(result.status, dcp::RegistrationPreparationStatus::kNotRequested);
    EXPECT_FALSE(result.context.has_value());
}

TEST(RegistrationHelperTest, RejectNonPositivePluginId)
{
    dcp::ModelRegistrationInput input = ValidRegistrationInput();
    input.pluginId = 0;

    const dcp::RegistrationPreparationResult result = dcp::PrepareRegistration(input);

    EXPECT_EQ(result.status, dcp::RegistrationPreparationStatus::kInvalidArgument);
}

TEST(RegistrationHelperTest, RejectPluginIdOutsidePhaseTwoProtocolRange)
{
    dcp::ModelRegistrationInput input = ValidRegistrationInput();
    input.pluginId = static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()) + 1;

    const dcp::RegistrationPreparationResult result = dcp::PrepareRegistration(input);

    EXPECT_EQ(result.status, dcp::RegistrationPreparationStatus::kIncompatiblePluginId);
    EXPECT_FALSE(result.context.has_value());
}

TEST(RegistrationHelperTest, ExposesProtocolCompatibilityCheckForPreListenValidation)
{
    EXPECT_TRUE(dcp::IsPluginIdCompatibleWithRegistrationProtocol(1));
    EXPECT_TRUE(dcp::IsPluginIdCompatibleWithRegistrationProtocol(std::numeric_limits<std::int32_t>::max()));
    EXPECT_FALSE(dcp::IsPluginIdCompatibleWithRegistrationProtocol(0));
    EXPECT_FALSE(dcp::IsPluginIdCompatibleWithRegistrationProtocol(
        static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()) + 1));
}

}  // namespace
