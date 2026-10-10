#include <fstream>
#include <string>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/codec/CalculationJson.h"
#include "acoustic/codec/SectionCodec.h"
#include "plugins/acoustic/AcousticExecutor.h"
#include "support/acoustic/MessageTestSupport.h"

namespace {
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
using namespace dcp;
using namespace dcp::acoustic;
using execution_contract::ExecutionCode;
TEST(AcousticSectionExecutorTest, ComputesExactReferenceAndReturnsBinaryBusinessSchema)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    ASSERT_TRUE(stream);
    nlohmann::json reference;
    stream >> reference;
    const auto task = test_support::TaskFromReference(reference.at("input"));
    const auto bytes = SectionCodec::EncodeTask(task.identity, task.preparation, task.input);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    plugin::AcousticSectionExecutor executor;
    plugin::ExecutionRequest request{
        "request.1",
        std::string(kSolveSectionOperation),
        {std::string(kSectionTaskSchema), 1, execution_contract::PayloadEncoding::kProtobuf,
         std::get<std::string>(bytes)}
    };
    const auto result = executor.Execute(request, {});
    ASSERT_EQ(result.Code(), ExecutionCode::kSucceeded) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.schema.id, kSectionResultSchema);
    EXPECT_EQ(
        std::get<ExecutionSuccess>(result.value).result.schema.encoding, execution_contract::PayloadEncoding::kProtobuf
    );
    const auto decoded = SectionCodec::DecodeResult(std::get<ExecutionSuccess>(result.value).result.bytes);
    ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(decoded));
    const auto& output = std::get<SectionResultMessage>(decoded);
    EXPECT_EQ(output.output.field.tlDb, reference.at("expected").at("tlDb").get<std::vector<double>>());
    EXPECT_EQ(output.output.field.rangeM, reference.at("expected").at("rangeM").get<std::vector<double>>());
    plugin::PluginExecutionContext limited;
    limited.maxResultBytes = 1;
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kInvalidArgument);
    limited = {};
    limited.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kCancelled);
    request.input.SetInlineSchema(
        {request.input.Schema().id, request.input.Schema().version, execution_contract::PayloadEncoding::kJson}
    );
    EXPECT_EQ(executor.Execute(request, {}).Code(), ExecutionCode::kInvalidArgument);
}
TEST(AcousticSectionExecutorTest, KeepsInvalidInputWorkCapacityAndDeadlineFailureMappings)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    const auto reference = nlohmann::json::parse(stream);
    auto task = test_support::TaskFromReference(reference.at("input"));
    plugin::AcousticSectionExecutor executor;
    const auto execute = [&](const plugin::PluginExecutionContext& context) {
        const auto bytes = SectionCodec::EncodeTask(task.identity, task.preparation, task.input);
        plugin::ExecutionRequest request{
            "failure-case",
            std::string(kSolveSectionOperation),
            {std::string(kSectionTaskSchema), 1, execution_contract::PayloadEncoding::kProtobuf,
             std::get<std::string>(bytes)}
        };
        return executor.Execute(request, context).Code();
    };
    task.input.sourceDepthM = 99999.0;
    EXPECT_EQ(execute({}), ExecutionCode::kInvalidArgument);
    task = test_support::TaskFromReference(reference.at("input"));
    task.input.grid.rangeCount = 2048;
    task.input.grid.depthCount = 1024;
    task.input.solver.verticalArray.enabled = true;
    task.input.solver.verticalArray.elementCount = 64;
    EXPECT_EQ(execute({}), ExecutionCode::kExecutionFailed);
    task = test_support::TaskFromReference(reference.at("input"));
    plugin::PluginExecutionContext deadline;
    deadline.deadline = std::chrono::steady_clock::now();
    deadline.stopRequested = [] { return true; };
    EXPECT_EQ(execute(deadline), ExecutionCode::kTimeout);
}
TEST(AcousticSectionExecutorTest, DescribesBuiltinSourceWithSamePlatformExecutionContract)
{
    const auto descriptor = plugin::AcousticDescriptor(std::string(64, 'a'));
    EXPECT_FALSE(descriptor.Validate().has_value());
    EXPECT_EQ(descriptor.release.pluginId, "dcp.acoustic");
    EXPECT_EQ(descriptor.metadata.source, PluginSource::kBuiltin);
    EXPECT_TRUE(descriptor.metadata.adapter.empty());
    ASSERT_EQ(descriptor.operations.size(), 2U);
    EXPECT_EQ(descriptor.operations[1].name, kSolveSectionOperation);
    EXPECT_EQ(descriptor.operations[1].input.encoding, execution_contract::PayloadEncoding::kProtobuf);
}
}  // namespace
