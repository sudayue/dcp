#include <filesystem>
#include <memory>
#include <stdexcept>

#include <brpc/server.h>
#include <gtest/gtest.h>

#include "application/ControlRuntime.h"
#include "infra/identity/Uuid.h"
#include "infra/memory/MemoryBudget.h"
#include "infra/storage/FileStore.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
class ControlRuntimeTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-control-runtime-" + GenerateUuidV4());
        m_options.role = PlatformRole::kControl;
        m_options.memoryBudget =
            std::make_shared<memory::MemoryBudget>(m_options.managedMemoryBytes, kPlatformTransferReserveBytes + 1);
        m_options.projection.dbPath = m_directory / "projection.db";
        storage::FileStoreOptions files;
        files.directory = m_directory / "payload";
        files.minFreeSize = 0;
        m_files = std::make_shared<storage::FileStore>(files);
    }

    void TearDown() override
    {
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }

    std::filesystem::path m_directory;
    PlatformOptions m_options = [] {
        PlatformOptions profile;
        profile.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        profile.managedMemoryBytes = 1024ULL * 1024 * 1024;
        return profile;
    }();
    std::shared_ptr<storage::FileStore> m_files;
};

TEST_F(ControlRuntimeTest, ControlOnlyRejectsLocalPortsBeforeReturningCallbacks)
{
    ControlRuntime control(m_options, GenerateUuidV4(), m_files, {}, std::nullopt);
    EXPECT_THROW(control.MakeLocalExecutionPorts(), std::logic_error);
    EXPECT_EQ(control.LocalDispatchCount(), 0U);
}

TEST_F(ControlRuntimeTest, FailedTaskConstructionReleasesProjectionOwnerBeforeRetry)
{
    auto invalid = m_options;
    invalid.taskLimits.maxRootTrees = 0;
    EXPECT_THROW((ControlRuntime(invalid, GenerateUuidV4(), m_files, {}, std::nullopt)), std::invalid_argument);
    // 若前一次部分构造保留owner，第二次正常构造会因目录冲突失败。
    EXPECT_NO_THROW((ControlRuntime(m_options, GenerateUuidV4(), m_files, {}, std::nullopt)));
}

TEST_F(ControlRuntimeTest, ProjectionWiringPreservesPrecisePendingReportCleanupOnReplacement)
{
    auto budget = std::make_shared<memory::MemoryBudget>(16 * 1024 * 1024);
    m_options.memoryBudget = budget;
    LocalExecutionPorts local;
    local.identity = {"127.0.0.1:23190", GenerateUuidV4()};
    local.capacity = 2;
    ControlRuntime control(m_options, GenerateUuidV4(), m_files, {}, local);
    // 整代在构造控制能力之后绑定投影，此调用不能覆盖报告清理责任。
    control.ConfigureProjection([] {});
    const auto ports = control.MakeLocalExecutionPorts();
    ASSERT_TRUE(ports.registration.registerNode(local.identity, local.capacity));
    brpc::Server server;
    control.RegisterServices(server);
    auto* rpc = dynamic_cast<dcp::node::NodeControlService*>(server.FindServiceByName("NodeControlService"));
    ASSERT_NE(rpc, nullptr);

    auto instance = test::AdvertisePlugin(
        test::MakePublication(
            {"dcp.report-cleanup", "1.0.0"}, "报告清理测试",
            {{"calculate", PayloadEncoding::kBinary, PayloadEncoding::kBinary}}
        ),
        "report-cleanup"
    );
    dcp::node::ReportPluginsChunkRequest request;
    request.set_endpoint(local.identity.endpoint);
    request.set_instance_id(local.identity.instanceId);
    request.set_report_sequence(1);
    request.set_total_plugins(2);
    protocol::WriteInstanceAdvertisement(instance, request.add_plugins());
    dcp::node::ReportPluginsChunkResponse response;
    rpc->ReportPluginsChunk(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.success()) << response.message();
    EXPECT_FALSE(response.committed());
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);

    auto replacement = local.identity;
    replacement.instanceId = GenerateUuidV4();
    ASSERT_TRUE(ports.registration.registerNode(replacement, local.capacity));
    // 不靠15秒接收期限或下一次心跳清扫，准确旧会话的移除立即归还接收正文。
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    request.set_instance_id(replacement.instanceId);
    request.set_total_plugins(1);
    request.set_finish(true);
    rpc->ReportPluginsChunk(nullptr, &request, &response, nullptr);
    EXPECT_TRUE(response.success()) << response.message();
    EXPECT_TRUE(response.committed());
    EXPECT_EQ(control.CaptureSnapshot().front().Instances().size(), 1U);
}
}  // namespace
}  // namespace dcp
