#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#include <dlfcn.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "plugins/framework/application/AbiPlugin.h"
#include "plugins/framework/application/PluginAbiLibrary.h"
#include "plugins/framework/execution/HostedExecution.h"
#include "plugins/framework/execution/PluginShutdown.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using Counter = uint64_t (*)();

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
    auto plugin = CreateAbiPlugin(instance, DescribeAbiPlugin(*instance));
    const auto ports = MakeAbiExecutionPorts(true);
    const auto released = reinterpret_cast<Counter>(dlsym(instance->library.get(), "DcpAbiFixtureReleased"));
    ASSERT_NE(released, nullptr);
    const auto first = released();
    PluginExecutionContext context;
    context.maxResultSize = 128;
    PluginShutdown shutdown;
    HostedInput input{{}, PayloadEncoding::kBinary, shutdown};
    for (const auto& test : std::array{
             std::pair{"bad_data", ExecutionCode::kInternal}, std::pair{"unknown", ExecutionCode::kInternal},
             std::pair{"failed", ExecutionCode::kExecutionFailed}, std::pair{"excess", ExecutionCode::kExecutionFailed}
         }) {
        const ExecutionRequest request("id", test.first, "abc", PayloadEncoding::kBinary);
        EXPECT_EQ(ports->execute(*plugin, request, context, input).outcome.Code(), test.second);
    }
    EXPECT_EQ(released(), first + 4);
    const ExecutionRequest stopped("id", "stopped", "", PayloadEncoding::kBinary);
    shutdown.Request(std::chrono::seconds(1));
    EXPECT_EQ(ports->execute(*plugin, stopped, context, input).outcome.Code(), ExecutionCode::kStopping);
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
    auto plugin = CreateAbiPlugin(instance, DescribeAbiPlugin(*instance), output.path);
    const auto ports = MakeAbiExecutionPorts(true);
    PluginExecutionConfig configuration;
    std::string error;
    ASSERT_TRUE(plugin->InitializeResources(configuration, error)) << error;
    const std::string bytes{"\0\xff\x1", 3};
    auto receiver = ports->beginInput(*plugin, bytes.size());
    ASSERT_FALSE(receiver.Write(bytes));
    PluginShutdown shutdown;
    HostedInput input{std::get<payload::Payload>(receiver.Finish()), PayloadEncoding::kBinary, shutdown};
    const ExecutionRequest request("snapshot-fixture", "echo", "", PayloadEncoding::kBinary);
    PluginExecutionContext context;
    EXPECT_TRUE(ports->execute(*plugin, request, context, input).outcome.IsSucceeded());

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
    auto consumer = CreateAbiPlugin(source, DescribeAbiPlugin(*source));
    auto other = CreateAbiPlugin(LoadAbiPlugin(DCP_ABI_FIXTURE, "{}"), DescribeAbiPlugin(*source));
    const auto ports = MakeAbiExecutionPorts(true);
    auto receiver = ports->beginInput(*consumer, 3);
    ASSERT_FALSE(receiver.Write("abc"));
    PluginShutdown shutdown;
    HostedInput input{std::get<payload::Payload>(receiver.Finish()), PayloadEncoding::kBinary, shutdown};
    const ExecutionRequest request("id", "echo", "", PayloadEncoding::kBinary);
    PluginExecutionContext context;
    EXPECT_EQ(ports->execute(*other, request, context, input).outcome.Code(), ExecutionCode::kInternal);

    const auto set = reinterpret_cast<void (*)(void (*)())>(dlsym(source->library.get(), "DcpAbiFixtureOnRelease"));
    const auto destroyed = reinterpret_cast<Counter>(dlsym(source->library.get(), "DcpAbiFixtureDestroyed"));
    ASSERT_NE(set, nullptr);
    ASSERT_NE(destroyed, nullptr);
    const auto before = destroyed();
    const auto entered = reentered;
    releasingInstance = source.get();
    set(ReenterRelease);
    auto result = ports->execute(*consumer, request, context, input);
    ASSERT_TRUE(result.nativeBody);
    EXPECT_EQ(result.nativeBody->MemoryBytes(), "abc");
    EXPECT_EQ(reentered, entered);
    input.native.reset();
    consumer.reset();
    source.reset();
    EXPECT_EQ(destroyed(), before);
    result.nativeBody.reset();
    releasingInstance = nullptr;
    EXPECT_EQ(destroyed(), before + 1);
    EXPECT_EQ(reentered, entered + 1);
    set(nullptr);
}
}  // namespace
}  // namespace dcp::plugin
