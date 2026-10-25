#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gflags/gflags.h>
#include <google/protobuf/unknown_field_set.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "contracts/PluginRegistration.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "node/NodeControlClient.h"
#include "node/NodeControlRpc.h"
#include "node/NodeDirectory.h"
#include "node/NodeProbeClient.h"
#include "node/NodeReportLimits.h"
#include "node/NodeService.h"
#include "node_execution.pb.h"
#include "projection/RuntimeDb.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/ScopeExit.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace brpc {
DECLARE_uint64(max_body_size);
}  // namespace brpc

namespace node_report_allocation_failure {
thread_local std::size_t requestedSize = 0;
thread_local std::size_t skippedMatches = 0;
thread_local bool triggered = false;

class Scope final
{
public:
    explicit Scope(std::size_t size, std::size_t skip = 0) noexcept
    {
        requestedSize = size;
        skippedMatches = skip;
        triggered = false;
    }
    ~Scope() { requestedSize = 0; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
}  // namespace node_report_allocation_failure

// 只在当前线程显式指定的容器分配尺寸上注入一次失败，不影响 brpc 后台线程。
[[gnu::noinline]] void* operator new(std::size_t size)
{
    if (node_report_allocation_failure::requestedSize != 0 && size == node_report_allocation_failure::requestedSize) {
        if (node_report_allocation_failure::skippedMatches == 0) {
            node_report_allocation_failure::requestedSize = 0;
            node_report_allocation_failure::triggered = true;
            throw std::bad_alloc();
        }
        --node_report_allocation_failure::skippedMatches;
    }
    if (auto* memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    throw std::bad_alloc();
}
[[gnu::noinline]] void* operator new[](std::size_t size)
{
    return ::operator new(size);
}
// GTest 也使用 nothrow 分配，必须共用本夹具的 malloc/free 配对。
[[gnu::noinline]] void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
[[gnu::noinline]] void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept
{
    return ::operator new(size, tag);
}
[[gnu::noinline]] void operator delete(void* memory) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete[](void* memory) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete(void* memory, std::size_t) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete[](void* memory, std::size_t) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete(void* memory, const std::nothrow_t&) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete[](void* memory, const std::nothrow_t&) noexcept
{
    std::free(memory);
}

namespace dcp {
namespace {
static_assert(std::is_nothrow_move_constructible_v<PluginInstanceAdvertisement>);
static_assert(std::is_nothrow_move_assignable_v<PluginInstanceAdvertisement>);

class NodeControlRpcTest : public ::testing::Test
{
protected:
    NodeControlRpcTest()
        : m_path("/tmp/dcp_master_control_" + GenerateUuidV4() + ".db")
        , m_db(RuntimeDbOptions{m_path, "master"})
        , m_service({})
        , m_rpc(
              m_service,
              [this](const std::string&) {
                  ++m_probes;
                  return m_probe;
              },
              {}, [this] { return m_reportNow; }
          )
    {
        m_db.Initialize(getpid());
        m_instanceId = GenerateUuidV4();
        m_probe = {true, m_instanceId, 4, {}};
        m_descriptor.publishedLimits = test::kTestPublishedLimits;
        m_descriptor.contract.release.pluginId = "test.echo";
        m_descriptor.displayName = "测试计算";
        m_descriptor.contract.release.version = "1.0";
        m_descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    }
    ~NodeControlRpcTest() override
    {
        m_db.Close();
        std::filesystem::remove(m_path);
        std::filesystem::remove(m_path + "-wal");
        std::filesystem::remove(m_path + "-shm");
    }
    dcp::node::RegisterWorkerRequest MakeRegister() const
    {
        dcp::node::RegisterWorkerRequest request;
        request.set_protocol_version(protocol::kRpcVersion);
        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(m_instanceId);
        request.set_capacity(4);
        return request;
    }
    bool Register()
    {
        dcp::node::RegisterWorkerResponse response;
        m_rpc.RegisterWorker(MakeRegister(), &response);
        return response.success();
    }
    dcp::node::ReportPluginsChunkRequest MakeReport() const
    {
        dcp::node::ReportPluginsChunkRequest request;
        request.set_report_sequence(++m_reportSequence);

        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(m_instanceId);
        protocol::WriteInstanceAdvertisement(test::AdvertisePlugin(m_descriptor, m_instanceId), request.add_plugins());
        request.set_total_plugins(1);
        request.set_finish(true);
        return request;
    }
    std::string m_path;
    RuntimeDb m_db;
    NodeService m_service;
    std::chrono::steady_clock::time_point m_reportNow = std::chrono::steady_clock::now();
    NodeControlRpc m_rpc;
    NodeProbeResult m_probe;
    std::string m_instanceId;
    PluginAdvertisement m_descriptor;
    int m_probes = 0;
    mutable std::uint64_t m_reportSequence = 0;
};

TEST_F(NodeControlRpcTest, MissingOrWrongVersionIsRejectedBeforeProbeAndDirectoryChange)
{
    auto request = MakeRegister();
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1}) {
        request.set_protocol_version(version);
        dcp::node::RegisterWorkerResponse response;
        m_rpc.RegisterWorker(request, &response);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(response.protocol_version(), protocol::kRpcVersion);
        EXPECT_NE(response.message().find("版本不匹配"), std::string::npos);
        EXPECT_EQ(m_probes, 0);
        EXPECT_EQ(m_service.NodeCount(), 0U);
    }
    ASSERT_TRUE(Register());
    const auto snapshot = m_service.CaptureSnapshot();
    request.set_instance_id(GenerateUuidV4());
    dcp::node::RegisterWorkerResponse response;
    m_rpc.RegisterWorker(request, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_probes, 1);
    ASSERT_EQ(m_service.CaptureSnapshot().size(), 1U);
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, snapshot.front().sequence);
}

TEST_F(NodeControlRpcTest, InvalidUuidAndEndpointAreRejectedBeforeProbe)
{
    auto request = MakeRegister();
    dcp::node::RegisterWorkerResponse response;

    request.set_instance_id("worker-a");
    m_rpc.RegisterWorker(request, &response);
    EXPECT_FALSE(response.success());
    request = MakeRegister();
    request.set_endpoint("127.0.0.1:0");
    m_rpc.RegisterWorker(request, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_probes, 0);
    EXPECT_TRUE(Register());
    EXPECT_EQ(m_probes, 1);
}

TEST_F(NodeControlRpcTest, PartialReportReservesBeforeDecodeAndReleasesOnlyOnPreciseDiscardOrExpiry)
{
    ASSERT_TRUE(Register());
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeControlRpc rpc(
        m_service, [](const std::string&) { return NodeProbeResult{}; }, {}, [this] { return m_reportNow; }, budget
    );
    auto request = MakeReport();
    request.set_total_plugins(2);
    request.set_finish(false);
    dcp::node::ReportPluginsChunkResponse response;
    rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
    rpc.DiscardReport({request.endpoint(), GenerateUuidV4()});
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);
    rpc.DiscardReport({request.endpoint(), request.instance_id()});
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    request.set_report_sequence(request.report_sequence() + 1);
    rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.success());
    m_reportNow += std::chrono::seconds(16);
    dcp::node::WorkerHeartbeatRequest heartbeat;
    heartbeat.set_endpoint(request.endpoint());
    heartbeat.set_instance_id(request.instance_id());
    dcp::node::WorkerHeartbeatResponse heartbeatResponse;
    rpc.WorkerHeartbeat(heartbeat, &heartbeatResponse);
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    auto blocker = budget->TryAcquire(budget->Limit());
    ASSERT_TRUE(blocker);
    request.set_report_sequence(request.report_sequence() + 1);
    rpc.ReportPluginsChunk(request, &response);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
}

TEST_F(NodeControlRpcTest, EncodedChunkLimitIncludesUnknownFieldsAndRejectsOneExtraByte)
{
    ASSERT_TRUE(Register());
    auto request = MakeReport();
    auto* unknown = request.GetReflection()->MutableUnknownFields(&request);
    std::string padding(kNodeReportChunkBytes, 'x');
    unknown->AddLengthDelimited(1000, padding);
    padding.resize(padding.size() - (request.ByteSizeLong() - kNodeReportChunkBytes));
    unknown->mutable_field(0)->set_length_delimited(padding);
    ASSERT_EQ(request.ByteSizeLong(), kNodeReportChunkBytes);
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.committed()) << response.message();
    const auto before = m_service.CaptureSnapshot();
    request.set_report_sequence(request.report_sequence() + 1);
    padding.push_back('x');
    unknown->mutable_field(0)->set_length_delimited(padding);
    ASSERT_EQ(request.ByteSizeLong(), kNodeReportChunkBytes + 1);
    m_rpc.ReportPluginsChunk(request, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, before.front().sequence);
}

TEST_F(NodeControlRpcTest, UnknownFieldsRemainChargedUntilPartialReportIsDiscarded)
{
    ASSERT_TRUE(Register());
    auto budget = std::make_shared<memory::MemoryBudget>(1024 * 1024);
    NodeControlRpc rpc(
        m_service, [](const std::string&) { return NodeProbeResult{}; }, {}, [this] { return m_reportNow; }, budget
    );
    auto request = MakeReport();
    request.set_total_plugins(2);
    request.set_finish(false);
    dcp::node::ReportPluginsChunkResponse response;
    rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.success());
    const auto baseUsage = budget->Snapshot().usedBytes;
    rpc.DiscardReport({request.endpoint(), request.instance_id()});
    request.set_report_sequence(request.report_sequence() + 1);
    request.GetReflection()->MutableUnknownFields(&request)->AddLengthDelimited(1000, std::string(4096, 'x'));
    request.mutable_plugins(0)->GetReflection()->MutableUnknownFields(request.mutable_plugins(0))->AddVarint(1000, 128);
    rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    EXPECT_GT(budget->Snapshot().usedBytes, baseUsage + 4096);
    rpc.DiscardReport({request.endpoint(), request.instance_id()});
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(NodeControlRpcTest, ContinuationAllocationFailureKeepsPrefixAndBothBudgetsUntilRetry)
{
    ASSERT_TRUE(Register());
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeControlRpc rpc(
        m_service, [](const std::string&) { return NodeProbeResult{}; }, {}, [this] { return m_reportNow; }, budget
    );
    auto first = MakeReport();
    first.set_total_plugins(2);
    first.set_finish(false);
    dcp::node::ReportPluginsChunkResponse response;
    rpc.ReportPluginsChunk(first, &response);
    ASSERT_TRUE(response.success());
    const auto beforeUsage = budget->Snapshot().usedBytes;
    auto last = first;
    last.clear_plugins();
    protocol::WriteInstanceAdvertisement(test::AdvertisePlugin(m_descriptor, m_instanceId, 1), last.add_plugins());
    last.set_offset(1);
    last.set_finish(true);
    {
        node_report_allocation_failure::Scope failInsert(2 * sizeof(PluginInstanceAdvertisement));
        rpc.ReportPluginsChunk(last, &response);
    }
    ASSERT_TRUE(node_report_allocation_failure::triggered);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(budget->Snapshot().usedBytes, beforeUsage);
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
    rpc.ReportPluginsChunk(last, &response);
    ASSERT_TRUE(response.committed()) << response.message();
    EXPECT_EQ(m_service.CaptureSnapshot().front().Instances().size(), 2U);
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(NodeControlRpcTest, FailedReplacementFirstChunkReleasesMemoryAndRecoversWithNewSequence)
{
    ASSERT_TRUE(Register());
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeControlRpc rpc(
        m_service, [](const std::string&) { return NodeProbeResult{}; }, {}, [this] { return m_reportNow; }, budget
    );
    auto first = MakeReport();
    dcp::node::ReportPluginsChunkResponse response;
    rpc.ReportPluginsChunk(first, &response);
    ASSERT_TRUE(response.committed());
    const auto snapshot = m_service.CaptureSnapshot();
    first.set_report_sequence(first.report_sequence() + 1);
    first.set_total_plugins(2);
    first.set_finish(false);
    rpc.ReportPluginsChunk(first, &response);
    ASSERT_TRUE(response.success());
    auto replacement = first;
    replacement.set_report_sequence(replacement.report_sequence() + 1);
    {
        // 第一次是 decoded 的单项数组，第二次是替换后暂存数组的首次插入。
        node_report_allocation_failure::Scope failInsert(sizeof(PluginInstanceAdvertisement), 1);
        rpc.ReportPluginsChunk(replacement, &response);
    }
    ASSERT_TRUE(node_report_allocation_failure::triggered);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, snapshot.front().sequence);
    replacement.set_report_sequence(replacement.report_sequence() + 1);
    replacement.set_total_plugins(1);
    replacement.set_finish(true);
    rpc.ReportPluginsChunk(replacement, &response);
    EXPECT_TRUE(response.committed()) << response.message();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(NodeControlRpcTest, CommitExceptionReturnsAdmissionAndMemoryForNewFullReport)
{
    std::size_t clockCalls = 0;
    bool failCommit = false;
    NodeServiceOptions serviceOptions;
    serviceOptions.clockNow = [&] {
        if (failCommit && ++clockCalls == 3) {
            throw std::bad_alloc();
        }
        return std::chrono::steady_clock::now();
    };
    NodeService service(serviceOptions);
    auto request = MakeReport();
    ASSERT_TRUE(service.RegisterNode(request.endpoint(), request.instance_id(), 4).accepted);
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeControlRpc rpc(
        service, [](const std::string&) { return NodeProbeResult{}; }, {},
        [] { return std::chrono::steady_clock::now(); }, budget
    );
    dcp::node::ReportPluginsChunkResponse response;
    failCommit = true;
    rpc.ReportPluginsChunk(request, &response);
    ASSERT_EQ(clockCalls, 3U);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(service.ListPluginPublications()).empty());
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    failCommit = false;
    request.set_report_sequence(request.report_sequence() + 1);
    rpc.ReportPluginsChunk(request, &response);
    EXPECT_TRUE(response.committed()) << response.message();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(NodeControlRpcTest, CommittingMemorySurvivesDiscardExpiryAndThrowingDirectoryNotification)
{
    ASSERT_TRUE(Register());
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeControlRpc rpc(
        m_service, [](const std::string&) { return NodeProbeResult{}; }, {}, [this] { return m_reportNow; }, budget
    );
    auto first = MakeReport();
    first.set_total_plugins(2);
    first.set_finish(false);
    dcp::node::ReportPluginsChunkResponse response;
    rpc.ReportPluginsChunk(first, &response);
    ASSERT_TRUE(response.success());
    auto last = first;
    last.clear_plugins();
    protocol::WriteInstanceAdvertisement(test::AdvertisePlugin(m_descriptor, m_instanceId, 1), last.add_plugins());
    last.set_offset(1);
    last.set_finish(true);
    std::promise<void> entered;
    auto enteredFuture = entered.get_future();
    std::promise<void> release;
    auto releaseFuture = release.get_future().share();
    m_service.ConfigureNotifications({}, [&] {
        entered.set_value();
        releaseFuture.wait();
        throw std::runtime_error("测试目录通知异常");
    });
    auto completed = std::async(std::launch::async, [&] {
        dcp::node::ReportPluginsChunkResponse result;
        rpc.ReportPluginsChunk(last, &result);
        return result;
    });
    bool released = false;
    const test::ScopeExit unblock([&] {
        if (!released) {
            release.set_value();
        }
        if (completed.valid()) {
            completed.wait();
        }
        m_service.ConfigureNotifications({}, {});
    });
    ASSERT_EQ(enteredFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto committingBytes = budget->Snapshot().usedBytes;
    ASSERT_GT(committingBytes, 0U);
    rpc.DiscardReport({last.endpoint(), last.instance_id()});
    m_reportNow += std::chrono::seconds(16);
    dcp::node::WorkerHeartbeatRequest heartbeat;
    heartbeat.set_endpoint(last.endpoint());
    heartbeat.set_instance_id(last.instance_id());
    dcp::node::WorkerHeartbeatResponse heartbeatResponse;
    rpc.WorkerHeartbeat(heartbeat, &heartbeatResponse);
    EXPECT_EQ(budget->Snapshot().usedBytes, committingBytes);
    EXPECT_EQ(completed.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    release.set_value();
    released = true;
    ASSERT_EQ(completed.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(completed.get().committed());
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(NodeControlRpcTest, ProbeMustConfirmCurrentInstanceAndCapacity)
{
    m_probe.instanceId = GenerateUuidV4();
    EXPECT_FALSE(Register());
    m_probe.instanceId = m_instanceId;
    m_probe.capacity = 8;
    EXPECT_FALSE(Register());
    EXPECT_EQ(m_service.NodeCount(), 0U);
    m_probe.capacity = 4;
    EXPECT_TRUE(Register());
}

TEST_F(NodeControlRpcTest, InvalidAndConflictingReportLeavePreviousFullSnapshot)
{
    ASSERT_TRUE(Register());
    auto request = MakeReport();
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    request.mutable_plugins(0)->mutable_plugin()->mutable_definition()->set_version("2.0");
    m_rpc.ReportPluginsChunk(request, &response);
    EXPECT_FALSE(response.success());
    request = MakeReport();
    request.mutable_plugins(0)->mutable_plugin()->mutable_definition()->clear_operations();
    m_rpc.ReportPluginsChunk(request, &response);
    EXPECT_FALSE(response.success());
    const auto current = std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications());
    ASSERT_EQ(current.size(), 1U);
    request = MakeReport();
    request.clear_plugins();
    request.set_total_plugins(0);
    m_rpc.ReportPluginsChunk(request, &response);
    EXPECT_TRUE(response.success());
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
}

TEST_F(NodeControlRpcTest, CapacityProfilesAreNeverCombined)
{
    ASSERT_TRUE(Register());
    m_descriptor.publishedLimits.maxInputBytes = 16;
    m_descriptor.publishedLimits.maxResultBytes = 4096;
    auto request = MakeReport();
    auto second = m_descriptor;
    second.displayName = "另一展示名称";
    second.publishedLimits.maxInputBytes = 1024;
    second.publishedLimits.maxResultBytes = 16;
    protocol::WriteInstanceAdvertisement(test::AdvertisePlugin(second, m_instanceId, 1), request.add_plugins());
    request.set_total_plugins(2);
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    const PluginSelection selection{
        {m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version}, "echo.copy"
    };
    const auto unavailable = m_service.ReserveNode(selection, 1025);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(unavailable));
    EXPECT_EQ(std::get<ReserveFailure>(unavailable), ReserveFailure::kNotFound);
    auto reserved = m_service.ReserveNode(selection, 100);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    EXPECT_EQ(std::get<NodeReservation>(reserved).Target().operation.maxResultBytes, 16U);
}

TEST_F(NodeControlRpcTest, ReplacementRejectsOldHeartbeatAndFullReport)
{
    ASSERT_TRUE(Register());
    auto oldReport = MakeReport();
    const auto oldInstance = m_instanceId;
    m_instanceId = GenerateUuidV4();
    m_probe.instanceId = m_instanceId;
    ASSERT_TRUE(Register());
    dcp::node::WorkerHeartbeatRequest request;

    request.set_endpoint("127.0.0.1:19001");
    request.set_instance_id(oldInstance);
    dcp::node::WorkerHeartbeatResponse heartbeat;
    m_rpc.WorkerHeartbeat(request, &heartbeat);
    EXPECT_FALSE(heartbeat.registered());
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(oldReport, &response);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
}

TEST_F(NodeControlRpcTest, UnavailableProjectionDoesNotPreventRegistrationOrRouting)
{
    m_db.Close();
    ASSERT_TRUE(Register());
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(MakeReport(), &response);
    ASSERT_TRUE(response.success()) << response.message();
    const PluginSelection selection{
        {m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version}, "echo.copy"
    };
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(m_service.ReserveNode(selection, 10)));
}

TEST_F(NodeControlRpcTest, SourceSequenceFencesDelayedSameInstanceReport)
{
    ASSERT_TRUE(Register());
    auto oldReport = MakeReport();
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(oldReport, &response);
    ASSERT_TRUE(response.success());
    auto latest = MakeReport();
    latest.clear_plugins();
    latest.set_total_plugins(0);
    m_rpc.ReportPluginsChunk(latest, &response);
    ASSERT_TRUE(response.success());
    m_rpc.ReportPluginsChunk(oldReport, &response);
    EXPECT_FALSE(response.success());
    latest.set_report_sequence(0);
    m_rpc.ReportPluginsChunk(latest, &response);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
}

TEST_F(NodeControlRpcTest, FullReportLimitIsSharedWithDirectoryAndRejectsWholeOversizedSnapshot)
{
    ASSERT_TRUE(Register());
    auto request = MakeReport();
    request.clear_plugins();
    dcp::node::ReportPluginsChunkResponse response;
    request.set_total_plugins(static_cast<std::uint32_t>(kMaxReportedPluginInstances));
    for (std::size_t offset = 0; offset < kMaxReportedPluginInstances; offset += 128) {
        request.clear_plugins();
        request.set_offset(static_cast<std::uint32_t>(offset));
        for (std::size_t index = offset; index < offset + 128; ++index) {
            protocol::WriteInstanceAdvertisement(
                test::AdvertisePlugin(m_descriptor, m_instanceId, index), request.add_plugins()
            );
        }
        request.set_finish(offset + 128 == kMaxReportedPluginInstances);
        m_rpc.ReportPluginsChunk(request, &response);
        ASSERT_TRUE(response.success()) << response.message();
        EXPECT_EQ(response.committed(), request.finish());
    }
    const auto snapshot = m_service.CaptureSnapshot();
    ASSERT_EQ(snapshot.size(), 1U);
    ASSERT_EQ(snapshot.front().Instances().size(), kMaxReportedPluginInstances);
    request = MakeReport();
    request.set_total_plugins(static_cast<std::uint32_t>(kMaxReportedPluginInstances + 1));
    request.set_finish(false);
    request.set_report_sequence(request.report_sequence() + 1);
    m_rpc.ReportPluginsChunk(request, &response);
    EXPECT_FALSE(response.success());
    const auto unchanged = m_service.CaptureSnapshot();
    ASSERT_EQ(unchanged.size(), 1U);
    EXPECT_EQ(unchanged.front().sequence, snapshot.front().sequence);
    EXPECT_EQ(unchanged.front().Instances().size(), kMaxReportedPluginInstances);
    EXPECT_FALSE(std::get<std::vector<dcp::AvailablePluginPublication>>(m_service.ListPluginPublications()).empty());
}

TEST_F(NodeControlRpcTest, OnlyCompleteOrderedChunksReplaceTheDirectoryAndPreserveReservations)
{
    ASSERT_TRUE(Register());
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(MakeReport(), &response);
    ASSERT_TRUE(response.committed());
    const auto oldSnapshot = m_service.CaptureSnapshot();
    const PluginSelection selection{
        {m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version}, "echo.copy"
    };
    auto reserved = m_service.ReserveNode(selection, 10);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    const auto reservedInstance = std::get<NodeReservation>(reserved).Target().pluginInstanceId;

    auto first = MakeReport();
    first.set_total_plugins(2);
    first.set_finish(false);
    m_rpc.ReportPluginsChunk(first, &response);
    ASSERT_TRUE(response.success());
    EXPECT_FALSE(response.committed());
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, oldSnapshot.front().sequence);
    EXPECT_EQ(m_service.CaptureSnapshot().front().Instances().size(), 1U);
    m_rpc.ReportPluginsChunk(first, &response);
    EXPECT_FALSE(response.success());

    auto last = first;
    last.clear_plugins();
    protocol::WriteInstanceAdvertisement(test::AdvertisePlugin(m_descriptor, m_instanceId, 1), last.add_plugins());
    last.set_offset(1);
    last.set_total_plugins(3);
    m_rpc.ReportPluginsChunk(last, &response);
    EXPECT_FALSE(response.success());
    last.set_offset(2);
    last.set_finish(true);
    m_rpc.ReportPluginsChunk(last, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, oldSnapshot.front().sequence);

    last.set_offset(1);
    last.set_total_plugins(2);
    m_rpc.ReportPluginsChunk(last, &response);
    ASSERT_TRUE(response.success()) << response.message();
    ASSERT_TRUE(response.committed());
    const auto complete = m_service.CaptureSnapshot();
    EXPECT_EQ(complete.front().Instances().size(), 2U);
    EXPECT_GT(complete.front().sequence, oldSnapshot.front().sequence);
    EXPECT_EQ(std::get<NodeReservation>(reserved).Target().pluginInstanceId, reservedInstance);
    last.set_report_sequence(last.report_sequence() + 1);
    m_rpc.ReportPluginsChunk(last, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, complete.front().sequence);
}

TEST_F(NodeControlRpcTest, PartialReportDeadlineIsAbsoluteAndDoesNotRefreshOnEachChunk)
{
    ASSERT_TRUE(Register());
    dcp::node::ReportPluginsChunkResponse response;
    m_rpc.ReportPluginsChunk(MakeReport(), &response);
    ASSERT_TRUE(response.committed());
    const auto sequence = m_service.CaptureSnapshot().front().sequence;
    auto chunk = MakeReport();
    chunk.set_total_plugins(3);
    chunk.set_finish(false);
    m_rpc.ReportPluginsChunk(chunk, &response);
    ASSERT_TRUE(response.success());
    m_reportNow += std::chrono::seconds(10);
    chunk.set_offset(1);
    chunk.clear_plugins();
    protocol::WriteInstanceAdvertisement(test::AdvertisePlugin(m_descriptor, m_instanceId, 1), chunk.add_plugins());
    m_rpc.ReportPluginsChunk(chunk, &response);
    ASSERT_TRUE(response.success());
    m_reportNow += std::chrono::seconds(6);
    chunk.set_offset(2);
    chunk.set_finish(true);
    m_rpc.ReportPluginsChunk(chunk, &response);
    EXPECT_FALSE(response.success());
    EXPECT_FALSE(response.committed());
    EXPECT_EQ(m_service.CaptureSnapshot().front().sequence, sequence);
    EXPECT_EQ(m_service.CaptureSnapshot().front().Instances().size(), 1U);
}

TEST_F(NodeControlRpcTest, PartialReportAdmissionAndPreciseSessionCleanupAreBounded)
{
    std::vector<dcp::node::ReportPluginsChunkRequest> reports;
    dcp::node::ReportPluginsChunkResponse response;
    for (std::size_t index = 0; index <= kMaxPendingNodeReports; ++index) {
        auto report = MakeReport();
        report.set_endpoint("127.0.0.1:" + std::to_string(19001 + index));
        report.set_instance_id(GenerateUuidV4());
        ASSERT_TRUE(m_service.RegisterNode(report.endpoint(), report.instance_id(), 4).accepted);
        report.set_total_plugins(2);
        report.set_finish(false);
        m_rpc.ReportPluginsChunk(report, &response);
        EXPECT_EQ(response.success(), index < kMaxPendingNodeReports);
        reports.push_back(std::move(report));
    }
    const NodeSessionIdentity oldSession{reports.front().endpoint(), reports.front().instance_id()};
    m_rpc.DiscardReport(oldSession);
    m_rpc.ReportPluginsChunk(reports.back(), &response);
    ASSERT_TRUE(response.success());
    // 延迟的旧实例清理不能删掉新实例已经开始的报告。
    auto replacement = reports.back();
    replacement.set_instance_id(GenerateUuidV4());
    ASSERT_TRUE(m_service.RegisterNode(replacement.endpoint(), replacement.instance_id(), 4).accepted);
    m_rpc.ReportPluginsChunk(replacement, &response);
    ASSERT_TRUE(response.success());
    m_rpc.DiscardReport({reports.back().endpoint(), reports.back().instance_id()});
    replacement.clear_plugins();
    protocol::WriteInstanceAdvertisement(
        test::AdvertisePlugin(m_descriptor, replacement.instance_id(), 1), replacement.add_plugins()
    );
    replacement.set_offset(1);
    replacement.set_finish(true);
    m_rpc.ReportPluginsChunk(replacement, &response);
    EXPECT_TRUE(response.committed()) << response.message();
}

TEST_F(NodeControlRpcTest, LargeDirectoryCrossesFourMiBFrameworkLimitUsingBoundedRpcChunks)
{
    const auto oldLimit = brpc::FLAGS_max_body_size;
    const test::ScopeExit restoreLimit([oldLimit] { brpc::FLAGS_max_body_size = oldLimit; });
    brpc::FLAGS_max_body_size = 4U * 1024 * 1024;
    m_descriptor.contract.operations.clear();
    for (std::size_t index = 0; index < 64; ++index) {
        auto name = "operation." + std::to_string(index);
        name.append(128 - name.size(), 'x');
        m_descriptor.contract.operations.push_back({std::move(name), PayloadEncoding::kJson, PayloadEncoding::kJson});
    }
    NodePluginReport report;
    report.session = {MakeRegister().endpoint(), m_instanceId};
    report.reportSequence = 1;
    std::size_t encodedBytes = 0;
    for (std::size_t index = 0; index < 512; ++index) {
        auto instance = test::AdvertisePlugin(m_descriptor, m_instanceId, index);
        dcp::common::PluginInstanceAdvertisement encoded;
        protocol::WriteInstanceAdvertisement(instance, &encoded);
        encodedBytes += encoded.ByteSizeLong();
        report.instances.push_back(std::move(instance));
    }
    ASSERT_GT(encodedBytes, 4U * 1024 * 1024);
    brpc::Server server;
    ASSERT_EQ(server.AddService(&m_rpc, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    const test::ScopeExit stopServer([&server] {
        server.Stop(0);
        server.Join();
    });
    const auto endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    NodeControlClient client({endpoint, 10000, 1000});
    const auto ports = client.Ports();
    ASSERT_TRUE(ports.registerNode(report.session, 4));
    ASSERT_TRUE(ports.report(report));
    const auto snapshot = m_service.CaptureSnapshot();
    ASSERT_EQ(snapshot.size(), 1U);
    EXPECT_EQ(snapshot.front().Instances().size(), report.instances.size());
    EXPECT_GT(snapshot.front().sequence, 0U);
    const auto committedInstances = report.instances.size();
    report.instances.resize(1);
    report.instances.front().advertisement.displayName.assign(kNodeReportChunkBytes, 'x');
    ++report.reportSequence;
    EXPECT_FALSE(ports.report(report));
    EXPECT_EQ(m_service.CaptureSnapshot().front().Instances().size(), committedInstances);
    report.instances.clear();
    ++report.reportSequence;
    ASSERT_TRUE(ports.report(report));
    EXPECT_TRUE(m_service.CaptureSnapshot().front().Instances().empty());
}

TEST_F(NodeControlRpcTest, CompleteReportRetainsAdmissionUntilDirectoryNotificationReturns)
{
    std::vector<dcp::node::ReportPluginsChunkRequest> reports;
    dcp::node::ReportPluginsChunkResponse response;
    for (std::size_t index = 0; index <= kMaxPendingNodeReports; ++index) {
        auto report = MakeReport();
        report.set_endpoint("127.0.0.1:" + std::to_string(19001 + index));
        report.set_instance_id(GenerateUuidV4());
        ASSERT_TRUE(m_service.RegisterNode(report.endpoint(), report.instance_id(), 4).accepted);
        report.set_total_plugins(2);
        report.set_finish(false);
        if (index < kMaxPendingNodeReports) {
            m_rpc.ReportPluginsChunk(report, &response);
            ASSERT_TRUE(response.success());
        }
        reports.push_back(std::move(report));
    }
    std::promise<void> entered;
    auto enteredFuture = entered.get_future();
    std::promise<void> release;
    auto releaseFuture = release.get_future().share();
    m_service.ConfigureNotifications({}, [&] {
        entered.set_value();
        releaseFuture.wait();
    });
    auto last = reports.front();
    last.clear_plugins();
    protocol::WriteInstanceAdvertisement(
        test::AdvertisePlugin(m_descriptor, last.instance_id(), 1), last.add_plugins()
    );
    last.set_offset(1);
    last.set_finish(true);
    auto completed = std::async(std::launch::async, [&] {
        dcp::node::ReportPluginsChunkResponse result;
        m_rpc.ReportPluginsChunk(last, &result);
        return result;
    });
    bool released = false;
    const test::ScopeExit unblock([&] {
        if (!released) {
            release.set_value();
        }
        if (completed.valid()) {
            completed.wait();
        }
        m_service.ConfigureNotifications({}, {});
    });
    ASSERT_EQ(enteredFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    m_rpc.DiscardReport({last.endpoint(), last.instance_id()});
    m_rpc.ReportPluginsChunk(reports.back(), &response);
    EXPECT_FALSE(response.success());
    release.set_value();
    released = true;
    ASSERT_EQ(completed.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(completed.get().committed());
    m_service.ConfigureNotifications({}, {});
    m_rpc.ReportPluginsChunk(reports.back(), &response);
    EXPECT_TRUE(response.success());
}

class ProbeWorker final : public dcp::node::NodeExecutionService
{
public:
    void WorkerProbe(
        google::protobuf::RpcController*, const dcp::node::WorkerProbeRequest*,
        dcp::node::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        response->set_protocol_version(version);
        response->set_instance_id(instanceId);
        response->set_capacity(capacity);
    }
    std::uint32_t capacity = 2;
    std::uint32_t version = protocol::kRpcVersion;
    std::string instanceId = GenerateUuidV4();
    int calls = 0;
};

TEST(WorkerProbeTest, RejectsZeroCapacityAndMalformedIdentityWithoutRetries)
{
    ProbeWorker service;
    brpc::Server server;
    ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    const auto endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    NodeProbeClient client({100, 500});
    EXPECT_TRUE(client.Probe(endpoint).succeeded);
    service.capacity = 0;
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    service.capacity = 2;
    service.instanceId = "bad-instance";
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    EXPECT_EQ(service.calls, 3);
    server.Stop(0);
    server.Join();
}

TEST(WorkerProbeTest, MissingOrWrongResponseVersionRejectsValidIdentityAndCapacity)
{
    ProbeWorker service;
    brpc::Server server;
    ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    test::ScopeExit stop([&] {
        server.Stop(0);
        server.Join();
    });
    const auto endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    NodeProbeClient client({100, 500});
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1}) {
        service.version = version;
        const auto result = client.Probe(endpoint);
        EXPECT_FALSE(result.succeeded);
        EXPECT_NE(result.message.find("版本不匹配"), std::string::npos);
    }
    service.version = protocol::kRpcVersion;
    EXPECT_TRUE(client.Probe(endpoint).succeeded);
    EXPECT_EQ(service.calls, 4);
}
}  // namespace
}  // namespace dcp
