#include <fstream>
#include <string>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/Codec/SectionCodec.h"
#include "acoustic/SectionTestSupport.h"
#include "plugins/Builtin/acoustic_tl/AcousticTlExecutor.h"

namespace {
using namespace dcp;
using namespace dcp::acoustic;
using execution_contract::ExecutionCode;
TEST(AcousticTlExecutorTest, ComputesExactReferenceAndReturnsBinaryBusinessSchema)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    ASSERT_TRUE(stream);
    nlohmann::json reference;
    stream >> reference;
    const auto task = test_support::TaskFromReference(reference.at("input"));
    const auto bytes = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    plugin::AcousticTlExecutor executor;
    plugin::ExecutionRequest request{"request.1",
                                     std::string(kTlOperation),
                                     {std::string(kSectionTaskSchema), 1,
                                      execution_contract::PayloadEncoding::kProtobuf, std::get<std::string>(bytes)}};
    const auto result = executor.Execute(request, {});
    ASSERT_EQ(result.Code(), ExecutionCode::kSucceeded) << result.Message();
    EXPECT_EQ(result.Result().schemaId, kSectionResultSchema);
    EXPECT_EQ(result.Result().encoding, execution_contract::PayloadEncoding::kProtobuf);
    const auto decoded = SectionCodec::DecodeResult(result.ResultData());
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    const auto& output = std::get<SectionResult>(decoded);
    EXPECT_EQ(output.tlDb, reference.at("expected").at("tlDb").get<std::vector<double>>());
    EXPECT_EQ(output.rangeM, reference.at("expected").at("rangeM").get<std::vector<double>>());
    plugin::PluginExecutionContext limited;
    limited.maxResultBytes = 1;
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kInvalidArgument);
    limited = {};
    limited.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kUnavailable);
    request.input.encoding = execution_contract::PayloadEncoding::kJson;
    EXPECT_EQ(executor.Execute(request, {}).Code(), ExecutionCode::kInvalidArgument);
}
TEST(AcousticTlExecutorTest, DescribesBuiltinSourceWithSamePlatformExecutionContract)
{
    const auto descriptor = plugin::AcousticTlDescriptor(std::string(64, 'a'));
    EXPECT_FALSE(ValidatePluginDescriptor(descriptor).has_value());
    EXPECT_EQ(descriptor.pluginId, "dcp.acoustic_tl");
    EXPECT_EQ(descriptor.source, PluginSource::kBuiltin);
    EXPECT_TRUE(descriptor.adapter.empty());
    ASSERT_EQ(descriptor.operations.size(), 1U);
    EXPECT_EQ(descriptor.operations[0].name, kTlOperation);
    EXPECT_EQ(descriptor.operations[0].input.encoding, execution_contract::PayloadEncoding::kProtobuf);
}
}  // namespace
