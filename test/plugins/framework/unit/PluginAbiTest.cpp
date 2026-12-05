#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#include <dlfcn.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "plugins/framework/execution/AbiPlugin.h"
#include "plugins/framework/execution/ChildCallSession.h"
#include "plugins/framework/execution/ExecutorResultPolicy.h"
#include "plugins/framework/execution/HostedExecution.h"
#include "plugins/framework/execution/PluginAbiLibrary.h"
#include "plugins/framework/execution/PluginShutdown.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using Counter = uint64_t (*)();

struct FixtureCall
{
    FixtureCall(std::string requestId, std::string operation, payload::Payload input, const PluginShutdown& shutdown)
        : children(request, budget, options, {})
        , call{request, budget, children, shutdown, stopped, std::move(input), {}, PayloadEncoding::kBinary, 1}
    {
        request.requestId = std::move(requestId);
        request.operation.operation.name = std::move(operation);
        request.operation.operation.inputEncoding = PayloadEncoding::kBinary;
        request.operation.maxResultBytes = 128;
    }

    PluginExecutionTask request;
    PluginExecutionBudget budget;
    std::shared_ptr<const ChildCallOptions> options = std::make_shared<ChildCallOptions>();
    ChildCallSession children;
    std::function<bool()> stopped = [] { return false; };
    HostedCall call;
};

TEST(PluginAbiTest, ExecutesInProcessFunctionTableAndReturnsInputCredit)
{
    auto instance = std::make_shared<AbiPluginInstance>();
    bool executed = false;
    instance->handle = reinterpret_cast<dcp_plugin_instance*>(&executed);
    instance->api.destroy = [](dcp_plugin_instance*) {};
    instance->api.execute = [](dcp_plugin_instance* handle, const dcp_plugin_call* call, dcp_plugin_buffer* output) {
        *reinterpret_cast<bool*>(handle) = true;
        auto text = std::make_unique<std::string>(View(call->input));
        call->release_input(call->user);
        output->bytes = Borrow(*text);
        output->owner = text.release();
        output->release = [](void* owner) { delete static_cast<std::string*>(owner); };
        return static_cast<int32_t>(DCP_PLUGIN_OK);
    };
    const auto descriptor = nlohmann::json::parse(R"({
        "plugin_id":"test.abi","display_name":"ABI 夹具","version":"1.0.0",
        "operations":[{"name":"echo","input_encoding":"binary","output_encoding":"binary",
                       "output_encodings":["binary"]}],
        "limits":{"max_running":1,"max_queued":0,"max_queued_size":0,
                  "max_input_size":128,"max_result_size":128}
    })");
    AbiPlugin plugin(instance, descriptor);
    PluginShutdown shutdown;
    FixtureCall request("in-process", "echo", payload::Payload(std::string("abc")), shutdown);
    request.call.inputAdmission = std::make_shared<int>(1);
    auto result = plugin.Execute(request.call);
    EXPECT_TRUE(executed);
    EXPECT_FALSE(request.call.inputAdmission);
    EXPECT_EQ(request.call.input.ByteSize(), 0U);
    ASSERT_TRUE(result.outcome.IsSucceeded());
    EXPECT_EQ(result.resultBody.MemoryBytes(), "abc");
}

TEST(PluginAbiTest, LoadsBaselineWithExtendedHostAndKeepsLongDescription)
{
    const auto instance = LoadAbiPlugin(DCP_ABI_BASELINE, "{}");
    EXPECT_EQ(instance->api.struct_size, DCP_PLUGIN_API_V1_SIZE);
    EXPECT_EQ(instance->api.open_input, nullptr);
    EXPECT_EQ(DescribeAbiPlugin(*instance).at("metadata").get<std::string>().size(), 70000U);
}

TEST(PluginAbiTest, InstallsOnlyBytesProvidedByAnOlderHost)
{
    const auto instance = LoadAbiPlugin(DCP_ABI_FIXTURE, "{}");
    const auto entry = reinterpret_cast<dcp_plugin_entry_fn>(dlsym(instance->library.get(), "dcp_plugin_entry_v1"));
    ASSERT_NE(entry, nullptr);

    // 真实入口仅拥有旧表前缀，尾部用于检测越界写。
    dcp_plugin_api table{};
    table.struct_size = DCP_PLUGIN_API_V1_SIZE;
    const auto untouched = table.open_input;
    EXPECT_EQ(entry(&table), DCP_PLUGIN_OK);
    EXPECT_EQ(table.struct_size, sizeof(table));
    EXPECT_EQ(table.open_input, untouched);
    EXPECT_NE(table.execute, nullptr);
    table.struct_size = DCP_PLUGIN_API_V1_SIZE - 1;
    EXPECT_EQ(entry(&table), DCP_PLUGIN_INVALID_INPUT);
}

TEST(PluginAbiTest, RejectsMissingEntryAndPartialOptionalTable)
{
    EXPECT_THROW(LoadAbiPlugin(DCP_ABI_NO_ENTRY, "{}"), std::invalid_argument);
    EXPECT_THROW(LoadAbiPlugin(DCP_ABI_INCOMPLETE, "{}"), std::invalid_argument);
}

TEST(PluginAbiTest, ReleasesInvalidFailedAndOversizedBuffersOnce)
{
    const auto instance = LoadAbiPlugin(DCP_ABI_FIXTURE, "{}");
    auto plugin = std::make_unique<AbiPlugin>(instance, DescribeAbiPlugin(*instance));
    const auto released = reinterpret_cast<Counter>(dlsym(instance->library.get(), "DcpAbiFixtureReleased"));
    ASSERT_NE(released, nullptr);
    const auto first = released();
    PluginShutdown shutdown;
    for (const auto& test : std::array{
             std::pair{"bad_data", ExecutionCode::kInternal}, std::pair{"unknown", ExecutionCode::kInternal},
             std::pair{"failed", ExecutionCode::kExecutionFailed}, std::pair{"excess", ExecutionCode::kExecutionFailed}
         }) {
        FixtureCall input("id", test.first, payload::Payload(std::string("abc")), shutdown);
        EXPECT_EQ(BoundCandidateResult(plugin->Execute(input.call), 128).outcome.Code(), test.second);
    }
    EXPECT_EQ(released(), first + 4);
    FixtureCall stopped("id", "stopped", {}, shutdown);
    shutdown.Request(std::chrono::seconds(1));
    EXPECT_EQ(plugin->Execute(stopped.call).outcome.Code(), ExecutionCode::kStopping);
}

TEST(PluginAbiTest, WritesTheActualNativeBinaryInputToAnEncodingSpecificSnapshot)
{
    auto name = (std::filesystem::temp_directory_path() / "dcp-abi-snapshot-XXXXXX").string();
    const auto* directory = mkdtemp(name.data());
    ASSERT_NE(directory, nullptr);
    struct SnapshotDirectory
    {
        std::filesystem::path path;
        ~SnapshotDirectory()
        {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } output{directory};

    const auto instance = LoadAbiPlugin(DCP_ABI_FIXTURE, "{}");
    auto plugin = std::make_unique<AbiPlugin>(instance, DescribeAbiPlugin(*instance), output.path);
    PluginExecutionConfig configuration;
    std::string error;
    ASSERT_TRUE(plugin->InitializeResources(configuration, error)) << error;
    const std::string bytes{"\0\xff\x1", 3};
    auto receiver = plugin->BeginNativeInput(bytes.size());
    ASSERT_FALSE(receiver.Write(bytes));
    PluginShutdown shutdown;
    FixtureCall input("snapshot-fixture", "echo", std::get<payload::Payload>(receiver.Finish()), shutdown);
    EXPECT_TRUE(plugin->Execute(input.call).outcome.IsSucceeded());

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    std::filesystem::path found;
    while (found.empty() && std::chrono::steady_clock::now() < deadline) {
        for (const auto& entry : std::filesystem::directory_iterator(output.path)) {
            if (entry.path().extension() == ".bin") {
                found = entry.path();
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(found.empty());
    std::ifstream stream(found, std::ios::binary);
    const std::string recorded((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    EXPECT_EQ(recorded, bytes);
    EXPECT_TRUE(plugin->DrainResourcesUntil(deadline));
}

uint64_t reentered = 0;
const AbiPluginInstance* releasingInstance = nullptr;

void ReenterRelease() noexcept
{
    try {
        if (releasingInstance && DescribeAbiPlugin(*releasingInstance).at("plugin_id") == "test.abi") {
            ++reentered;
        }
    } catch (...) {
        // 失败由测试中的进入次数断言观察，异常不能越过释放回调。
    }
}

TEST(PluginAbiTest, InputIsGenerationBoundAndOutputStaysOwnedUntilConsumerReleasesIt)
{
    auto source = LoadAbiPlugin(DCP_ABI_FIXTURE, "{}");
    auto consumer = std::make_unique<AbiPlugin>(source, DescribeAbiPlugin(*source));
    auto other = std::make_unique<AbiPlugin>(LoadAbiPlugin(DCP_ABI_FIXTURE, "{}"), DescribeAbiPlugin(*source));
    auto receiver = consumer->BeginNativeInput(3);
    ASSERT_FALSE(receiver.Write("abc"));
    PluginShutdown shutdown;
    FixtureCall input("id", "echo", std::get<payload::Payload>(receiver.Finish()), shutdown);
    EXPECT_EQ(other->Execute(input.call).outcome.Code(), ExecutionCode::kInternal);

    const auto set = reinterpret_cast<void (*)(void (*)())>(dlsym(source->library.get(), "DcpAbiFixtureOnRelease"));
    const auto destroyed = reinterpret_cast<Counter>(dlsym(source->library.get(), "DcpAbiFixtureDestroyed"));
    ASSERT_NE(set, nullptr);
    ASSERT_NE(destroyed, nullptr);
    const auto before = destroyed();
    const auto entered = reentered;
    releasingInstance = source.get();
    set(ReenterRelease);
    auto result = consumer->Execute(input.call);
    ASSERT_TRUE(result.outcome.IsSucceeded());
    EXPECT_EQ(result.resultBody.MemoryBytes(), "abc");
    EXPECT_EQ(reentered, entered);
    input.call.input = {};
    consumer.reset();
    source.reset();
    EXPECT_EQ(destroyed(), before);
    result.resultBody = {};
    releasingInstance = nullptr;
    EXPECT_EQ(destroyed(), before + 1);
    EXPECT_EQ(reentered, entered + 1);
    set(nullptr);
}
}  // namespace
}  // namespace dcp::plugin
