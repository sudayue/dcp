#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "plugins/Model/Registration/RegistrationHelper.h"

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
    ASSERT_TRUE(request.has_plugin_descriptor());
    EXPECT_EQ(request.plugin_descriptor().plugin_id(), 7);
    EXPECT_EQ(request.plugin_descriptor().type(), dcp::v1::PLUGIN_TYPE_MODEL);
    ASSERT_TRUE(request.plugin_descriptor().has_model());
    EXPECT_EQ(request.plugin_descriptor().model().algorithm(), "PROPOGATION_TL");
    EXPECT_EQ(request.model_info_json(), R"({"name":"known_model"})");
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

TEST(RegistrationHelperTest, PreservePluginIdBeyondInt32Range)
{
    dcp::ModelRegistrationInput input = ValidRegistrationInput();
    input.pluginId = static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()) + 1;

    const dcp::RegistrationPreparationResult result = dcp::PrepareRegistration(input);

    ASSERT_TRUE(result.IsPrepared());
    EXPECT_EQ(result.context->registrationRequest.plugin_descriptor().plugin_id(), input.pluginId);
}

TEST(RegistrationHelperTest, RejectModelWithoutExactlyOneAlgorithm)
{
    dcp::ModelRegistrationInput input = ValidRegistrationInput();
    input.algorithms.clear();
    EXPECT_EQ(dcp::RegistrationPreparationStatus::kInvalidArgument, dcp::PrepareRegistration(input).status);

    input.algorithms = {"first", "second"};
    EXPECT_EQ(dcp::RegistrationPreparationStatus::kInvalidArgument, dcp::PrepareRegistration(input).status);
}

TEST(RegistrationHelperTest, MakeRegistrationInputFromDescriptor)
{
    dcp::plugin::PluginDescriptor descriptor;
    descriptor.identity.pluginId = 42;
    descriptor.identity.kind = dcp::plugin::PluginKind::kModel;
    descriptor.identity.name = "test_model";
    descriptor.identity.packageVersion = "2.0";
    descriptor.contractDigest = "abcdef0123456789";
    descriptor.modelInfoJson = R"({"name":"test_model"})";
    descriptor.capabilities = {"ALGO_A"};

    dcp::RegistrationEndpointContext endpointContext;
    endpointContext.workerEndpoint = "127.0.0.1:8720";
    endpointContext.instanceId = "inst-1";
    endpointContext.advertisedEndpoint = "127.0.0.1:9000";

    const dcp::ModelRegistrationInput input = dcp::MakeRegistrationInput(descriptor, endpointContext);

    EXPECT_EQ(input.pluginId, 42);
    EXPECT_EQ(input.modelName, "test_model");
    EXPECT_EQ(input.runtimeVersion, "2.0");
    EXPECT_EQ(input.metadataDigest, "abcdef0123456789");
    EXPECT_EQ(input.modelInfoJson, R"({"name":"test_model"})");
    ASSERT_EQ(input.algorithms.size(), 1U);
    EXPECT_EQ(input.algorithms.front(), "ALGO_A");
    EXPECT_EQ(input.workerEndpoint, "127.0.0.1:8720");
    EXPECT_EQ(input.instanceId, "inst-1");
    EXPECT_EQ(input.advertisedEndpoint, "127.0.0.1:9000");

    const dcp::RegistrationPreparationResult result = dcp::PrepareRegistration(input);
    ASSERT_TRUE(result.IsPrepared());
    EXPECT_EQ(result.context->registrationRequest.route_key(), "model/42");
}

}  // namespace
