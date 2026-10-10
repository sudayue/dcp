#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "node_control_v6.pb.h"
#include "node_execution_v6.pb.h"
#include "platform/node/PluginPublication.h"
#include "plugin_registration_v6.pb.h"
#include "plugin_runtime_v6.pb.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp::protocol::v6 {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {

constexpr char kInstanceId[] = "00000000-0000-4000-8000-000000000001";
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::PayloadEncoding;

PluginPublication MakeDescriptor()
{
    PluginPublication value;
    value.release.pluginId = "dcp.binary_echo";
    value.metadata.displayName = "二进制合同验证";
    value.release.version = "1.0";
    value.release.packageDigest = std::string(64, 'a');
    value.operations = {
        {"test.echo",
         {"test.echo.input", 1, PayloadEncoding::kProtobuf},
         {"test.echo.result", 1, PayloadEncoding::kProtobuf}}
    };
    return value;
}

BoundExecution MakeInvocation()
{
    const auto descriptor = MakeDescriptor();
    BoundExecution value;
    value.target = {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest};
    value.request = {
        "request-1", "test.echo", {"test.echo.input", 1, PayloadEncoding::kProtobuf, std::string("\0\xff\x80\x12", 4)}
    };
    value.binding = {kInstanceId, kInstanceId, kInstanceId, kInstanceId, kInstanceId};
    value.remainingTimeoutMs = 1000;
    value.maxResultBytes = 1024;
    return value;
}

TEST(ExecutionWireContractTest, DescriptorRoundTripValidatesFullOperationAndCapacity)
{
    const auto descriptor = MakeDescriptor();
    common::v6::PluginPublication encoded;
    WritePublication(descriptor, &encoded);
    std::string error;
    const auto decoded = ReadPublication(encoded, error);
    if (!decoded) {
        ADD_FAILURE() << error;
        return;
    }
    EXPECT_EQ(decoded->release, descriptor.release);
    EXPECT_EQ(decoded->metadata, descriptor.metadata);
    EXPECT_EQ(decoded->operations, descriptor.operations);
    EXPECT_EQ(decoded->limits, descriptor.limits);
    encoded.mutable_operations(0)->mutable_input()->set_encoding(common::v6::PAYLOAD_ENCODING_UNSPECIFIED);
    EXPECT_FALSE(ReadPublication(encoded, error));
    EXPECT_FALSE(error.empty());
}

TEST(ExecutionWireContractTest, BinaryInputSurvivesSerializationWithRemainingDeadlineAndBudget)
{
    const auto invocation = MakeInvocation();
    execution::v6::ExecuteRequest encoded;
    WriteInvocation(dcp::test::CloneInvocation(invocation), kInstanceId, &encoded);
    const std::string bytes = encoded.SerializeAsString();
    execution::v6::ExecuteRequest parsed;
    ASSERT_TRUE(parsed.ParseFromString(bytes));
    std::string error;
    const auto decoded = ReadInvocation(parsed, 4, error);
    if (!decoded) {
        ADD_FAILURE() << error;
        return;
    }
    EXPECT_EQ(decoded->request.input.InlineData(), invocation.request.input.InlineData());
    EXPECT_EQ(decoded->target.packageDigest, invocation.target.packageDigest);
    EXPECT_EQ(decoded->remainingTimeoutMs, 1000U);
    EXPECT_EQ(decoded->maxResultBytes, 1024U);
    EXPECT_FALSE(ReadInvocation(parsed, 3, error));
}

TEST(ExecutionWireContractTest, InvalidProtocolIdentitySchemaAndBudgetsAreRejected)
{
    execution::v6::ExecuteRequest request;
    WriteInvocation(MakeInvocation(), kInstanceId, &request);
    const auto valid = request;
    std::string error;
    request.set_protocol_version(2);
    EXPECT_FALSE(ReadInvocation(request, 4, error));
    request = valid;
    request.set_expected_instance_id("reused-invalid-instance");
    EXPECT_FALSE(ReadInvocation(request, 4, error));
    request = valid;
    request.set_remaining_timeout_ms(0);
    EXPECT_FALSE(ReadInvocation(request, 4, error));
    request = valid;
    request.set_remaining_timeout_ms(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(ReadInvocation(request, 4, error));
    request = valid;
    request.set_max_result_bytes(0);
    EXPECT_FALSE(ReadInvocation(request, 4, error));
    request = valid;
    request.mutable_input()->mutable_inline_payload()->mutable_schema()->set_version(0);
    EXPECT_FALSE(ReadInvocation(request, 4, error));
    request = valid;
    request.mutable_target()->set_plugin_id("model/7");
    EXPECT_FALSE(ReadInvocation(request, 4, error));
}

TEST(ExecutionWireContractTest, SuccessPreservesTypedBytesAndActualInstanceReceipt)
{
    const auto invocation = MakeInvocation();
    const auto selection = execution_contract::MakePluginSelection(invocation);
    const PayloadSchema output{"test.echo.result", 1, PayloadEncoding::kProtobuf};
    execution::v6::ExecuteResponse response;
    WriteOutcome(
        invocation.request.requestId, selection, output, kInstanceId,
        dcp::test::CompleteExecutorResult(
            dcp::plugin::ExecutorOutcome::Succeeded(invocation.request.input.InlineData()), selection, output,
            kInstanceId
        ),
        &response
    );
    EXPECT_EQ(response.outcome_case(), execution::v6::ExecuteResponse::kResult);
    EXPECT_FALSE(response.has_error());
    const auto outcome = ReadOutcome(std::move(response), invocation.request.requestId, selection, output, 1024);
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.InlineData(), invocation.request.input.InlineData());
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.Schema().id, output.id);
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.Schema().encoding, PayloadEncoding::kProtobuf);
    const auto receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    if (receipt.pluginInstanceId.empty()) {
        ADD_FAILURE() << "成功 RPC 丢失实际实例回执";
        return;
    }
    EXPECT_EQ(receipt.pluginInstanceId, kInstanceId);
    EXPECT_EQ(receipt.target.packageDigest, invocation.target.packageDigest);
}

TEST(ExecutionWireContractTest, ErrorHasNoResultAndPreservesExternalCodeUncertaintyAndRawDiagnostics)
{
    const auto invocation = MakeInvocation();
    const auto selection = execution_contract::MakePluginSelection(invocation);
    const PayloadSchema output{"test.echo.result", 1, PayloadEncoding::kProtobuf};
    const std::string diagnostics("\0\xff\x80", 3);
    execution::v6::ExecuteResponse response;
    WriteOutcome(
        invocation.request.requestId, selection, output, kInstanceId,
        ExecutionOutcome::Failed(ExecutionCode::kTimeout, "算法仍可能继续", diagnostics, 17, true), &response
    );
    EXPECT_EQ(response.outcome_case(), execution::v6::ExecuteResponse::kError);
    EXPECT_FALSE(response.has_result());
    const auto outcome = ReadOutcome(std::move(response), invocation.request.requestId, selection, output, 1024);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).externalCode, 17);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).diagnostics, diagnostics);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_FALSE(outcome.IsSucceeded());
}

TEST(ExecutionWireContractTest, ChangedReleaseWrongCorrelationMissingOutcomeAndOversizedSuccessAreFailures)
{
    const auto invocation = MakeInvocation();
    const auto selection = execution_contract::MakePluginSelection(invocation);
    const PayloadSchema output{"test.echo.result", 1, PayloadEncoding::kProtobuf};
    execution::v6::ExecuteResponse response;
    WriteOutcome(
        invocation.request.requestId, selection, output, kInstanceId,
        dcp::test::CompleteExecutorResult(
            dcp::plugin::ExecutorOutcome::Succeeded(std::string(4, 'x')), selection, output, kInstanceId
        ),
        &response
    );
    const auto valid = response;
    response.mutable_result()->mutable_target()->set_package_digest(std::string(64, 'b'));
    EXPECT_FALSE(ReadOutcome(response, invocation.request.requestId, selection, output, 1024).IsSucceeded());
    response = valid;
    response.set_request_id("unrelated-request");
    EXPECT_FALSE(ReadOutcome(response, invocation.request.requestId, selection, output, 1024).IsSucceeded());
    response = valid;
    response.clear_outcome();
    EXPECT_FALSE(ReadOutcome(response, invocation.request.requestId, selection, output, 1024).IsSucceeded());
    EXPECT_FALSE(ReadOutcome(valid, invocation.request.requestId, selection, output, 3).IsSucceeded());
}

TEST(ExecutionWireContractTest, WrongExecutorOutputSchemaCannotBecomeSuccessfulWireData)
{
    const auto invocation = MakeInvocation();
    const auto selection = execution_contract::MakePluginSelection(invocation);
    const PayloadSchema output{"test.echo.result", 1, PayloadEncoding::kProtobuf};
    execution::v6::ExecuteResponse response;
    auto outcome = ExecutionOutcome::Succeeded(
        {"wrong.result", 1, PayloadEncoding::kProtobuf, "unexpected"}, {},
        {invocation.target, invocation.request.operation, kInstanceId}
    );
    EXPECT_THROW(
        WriteOutcome(invocation.request.requestId, selection, output, kInstanceId, std::move(outcome), &response),
        std::invalid_argument
    );
    EXPECT_EQ(outcome.Code(), ExecutionCode::kSucceeded);
    EXPECT_FALSE(response.has_error());
    EXPECT_FALSE(response.has_result());
}

TEST(ExecutionWireContractTest, PluginAndWorkerUseTheSameExecutionMessages)
{
    const auto* pluginMethod = plugin::v6::PluginRuntimeService::descriptor()->FindMethodByName("Execute");
    const auto* workerMethod = node::v6::NodeExecutionService::descriptor()->FindMethodByName("Execute");
    ASSERT_NE(pluginMethod, nullptr);
    ASSERT_NE(workerMethod, nullptr);
    EXPECT_EQ(pluginMethod->input_type(), workerMethod->input_type());
    EXPECT_EQ(pluginMethod->output_type(), workerMethod->output_type());
    EXPECT_EQ(pluginMethod->input_type()->full_name(), "dcp.execution.v6.ExecuteRequest");
}

TEST(ExecutionWireContractTest, MissingReceiptIsEncodingFailureWithoutChangingBusinessResult)
{
    const auto invocation = MakeInvocation();
    const auto selection = execution_contract::MakePluginSelection(invocation);
    const PayloadSchema output{"test.echo.result", 1, PayloadEncoding::kProtobuf};
    ExecutionOutcome outcome{ExecutionSuccess{{output.id, output.version, output.encoding, "result"}, {}}, {}};
    execution::v6::ExecuteResponse response;
    EXPECT_THROW(
        WriteOutcome(invocation.request.requestId, selection, output, kInstanceId, std::move(outcome), &response),
        std::invalid_argument
    );
    EXPECT_EQ(outcome.Code(), ExecutionCode::kSucceeded);
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.InlineData(), "result");
    EXPECT_FALSE(response.has_error());
    EXPECT_FALSE(response.has_result());
}

}  // namespace
}  // namespace dcp::protocol::v6
