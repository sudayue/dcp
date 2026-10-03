#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "DcpJobClient.h"
#include "Identity/Uuid.h"
#include "acoustic/Codec/SectionCodec.h"
#include "dcp/acoustic/AcousticClient.h"

namespace {
using namespace dcp::acoustic;
using namespace std::chrono_literals;
using Json = nlohmann::json;
class AcousticSdkTransportTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_server.Get("/api/dcp/v2/plugins/dcp.acoustic_tl", [this](const auto&, auto& response) {
            ++m_discoveries;
            std::this_thread::sleep_for(std::chrono::milliseconds(m_discoveryDelayMs.load()));
            auto release =
                Json{{"version", "2.2.0"},
                     {"package_digest", std::string(64, 'a')},
                     {"operations",
                      Json::array(
                          {{{"name", kTlOperation},
                            {"input", {{"id", kSectionTaskSchema}, {"version", 1}, {"encoding", "protobuf"}}},
                            {"output", {{"id", kSectionResultSchema}, {"version", 1}, {"encoding", "protobuf"}}}}})}};
            Json releases = Json::array({release});
            if (m_multipleVersions) {
                release["version"] = "3.0.0";
                release["package_digest"] = std::string(64, 'b');
                releases.push_back(release);
            }
            response.set_content(Json{{"plugin_id", "dcp.acoustic_tl"}, {"releases", releases}}.dump(),
                                 "application/json");
        });
        m_server.Post("/api/dcp/v2/plugins/dcp.acoustic_tl/jobs", [this](const auto& request, auto& response) {
            ++m_submissions;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_headers = request.headers;
                m_input = request.body;
                m_requestId = request.get_header_value("DCP-Request-Id");
            }
            if (m_rejectCapacity) {
                response.status = 503;
                return;
            }
            if (m_lostAcknowledgement) {
                response.set_content_provider(10, "application/json",
                                              [](std::size_t, std::size_t, httplib::DataSink&) { return false; });
                return;
            }
            auto body = Identity();
            body["result_retention_ms"] = 60000;
            if (m_wrongAcknowledgement) {
                body["package_digest"] = std::string(64, 'b');
            }
            response.status = 202;
            response.set_content(body.dump(), "application/json");
        });
        m_server.Get("/api/dcp/v2/jobs/" + m_jobId, [this](const auto&, auto& response) {
            auto body = Identity();
            if (m_running) {
                body["state"] = "running";
            } else if (m_remoteFailure) {
                body["state"] = "failed";
                body["error"] = {{"message", "外部求解失败"},
                                 {"execution_may_continue", false},
                                 {"external_code", 17},
                                 {"diagnostics", "独立诊断"}};
            } else {
                body["state"] = "succeeded";
                body["result_bytes"] = m_resultBytes.size();
                body["result_expired"] = m_expired.load();
                body["result_schema"] = {{"id", kSectionResultSchema}, {"version", 1}, {"encoding", "protobuf"}};
                body["execution_receipt"] = {{"plugin_id", "dcp.acoustic_tl"},
                                             {"version", "2.2.0"},
                                             {"package_digest", std::string(64, 'a')},
                                             {"operation", kTlOperation},
                                             {"plugin_instance_id", m_instanceId}};
            }
            if (m_wrongStatusIdentity) {
                body["request_id"] = "another-request";
            }
            response.set_content(body.dump(), "application/json");
        });
        m_server.Get("/api/dcp/v2/jobs/" + m_jobId + "/result", [this](const auto&, auto& response) {
            response.set_header("DCP-Plugin-Id", "dcp.acoustic_tl");
            response.set_header("DCP-Plugin-Version", "2.2.0");
            response.set_header("DCP-Package-Digest", std::string(64, 'a'));
            response.set_header("DCP-Operation", std::string(kTlOperation));
            response.set_header("DCP-Request-Id", "task-1");
            response.set_header("DCP-Result-Schema", std::string(kSectionResultSchema));
            response.set_header("DCP-Result-Schema-Version", "1");
            response.set_header("DCP-Result-Bytes", std::to_string(m_resultBytes.size()));
            response.set_header("DCP-Plugin-Instance-Id",
                                m_wrongDownloadIdentity ? dcp::GenerateUuidV4() : m_instanceId);
            response.set_content(m_resultBytes, "application/x-protobuf");
        });
        const auto port = m_server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        m_options.endpoint = "http://127.0.0.1:" + std::to_string(port);
        m_options.requestTimeout = 100ms;
        m_thread = std::thread([this] { m_server.listen_after_bind(); });
        const auto limit = std::chrono::steady_clock::now() + 2s;
        while (!m_server.is_running() && std::chrono::steady_clock::now() < limit) {
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_TRUE(m_server.is_running());
    }
    void TearDown() override
    {
        m_server.stop();
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }
    std::pair<httplib::Headers, std::string> SubmittedInput()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return {m_headers, m_input};
    }
    Json Identity() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return {{"plugin_id", "dcp.acoustic_tl"}, {"version", "2.2.0"},        {"package_digest", std::string(64, 'a')},
                {"operation", kTlOperation},      {"request_id", m_requestId}, {"job_id", m_jobId}};
    }
    CalculationDeadline Deadline() const { return std::chrono::steady_clock::now() + 3s; }
    const ImplementationInfo m_implementation{"dcp.acoustic_tl", "2.2.0", std::string(64, 'a')};
    const std::string m_jobId = dcp::GenerateUuidV4();
    const std::string m_instanceId = dcp::GenerateUuidV4();
    const std::string m_resultBytes{"binary\0x", 8};
    ClientOptions m_options;
    httplib::Headers m_headers;
    std::string m_input;
    std::atomic<int> m_submissions{0};
    std::atomic<int> m_discoveries{0};
    std::atomic<int> m_discoveryDelayMs{0};
    std::atomic<bool> m_multipleVersions = false;
    std::atomic<bool> m_rejectCapacity = false;
    std::atomic<bool> m_lostAcknowledgement = false;
    std::atomic<bool> m_wrongAcknowledgement = false;
    std::atomic<bool> m_running = false;
    std::atomic<bool> m_remoteFailure = false;
    std::atomic<bool> m_expired = false;
    std::atomic<bool> m_wrongStatusIdentity = false;
    std::atomic<bool> m_wrongDownloadIdentity = false;

private:
    httplib::Server m_server;
    std::thread m_thread;
    mutable std::mutex m_mutex;
    std::string m_requestId = "task-1";
};
TEST_F(AcousticSdkTransportTest, ExplicitSelectionFreezesVersionAndDigestAndNeverChoosesNewest)
{
    m_multipleVersions = true;
    DcpJobClient ambiguous(m_options);
    const auto discovery = ambiguous.Discover(Deadline());
    ASSERT_TRUE(std::holds_alternative<CalculationError>(discovery));
    EXPECT_EQ(std::get<CalculationError>(discovery).code, CalculationErrorCode::kImplementationAmbiguous);
    m_options.version = "2.2.0";
    DcpJobClient selected(m_options);
    const auto exact = selected.Discover(Deadline());
    ASSERT_TRUE(std::holds_alternative<ImplementationInfo>(exact));
    EXPECT_EQ(std::get<ImplementationInfo>(exact).packageDigest, std::string(64, 'a'));
    const std::string bytes{"input\0bytes", 11};
    const auto job = selected.Submit(std::get<ImplementationInfo>(exact), "task-1", bytes, 1024, Deadline());
    ASSERT_FALSE(job.failure);
    EXPECT_EQ(job.job.jobId, m_jobId);
    const auto submitted = SubmittedInput();
    EXPECT_EQ(submitted.second, bytes);
    EXPECT_EQ(submitted.first.count("Content-Type"), 1U);
    EXPECT_EQ(submitted.first.find("DCP-Plugin-Version")->second, "2.2.0");
    EXPECT_EQ(submitted.first.find("DCP-Package-Digest")->second, std::string(64, 'a'));
    EXPECT_EQ(m_submissions.load(), 1);
}
TEST_F(AcousticSdkTransportTest, BinaryDownloadRequiresMatchingResultAndInstanceReceipt)
{
    DcpJobClient client(m_options);
    auto admitted = client.Submit(m_implementation, "task-1", {}, 1024, Deadline());
    ASSERT_FALSE(admitted.failure);
    auto status = client.Poll(admitted.job, m_implementation, Deadline());
    ASSERT_TRUE(std::holds_alternative<JobSnapshot>(status));
    auto bytes = client.Download(admitted.job, m_implementation, std::get<JobSnapshot>(status), Deadline());
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    EXPECT_EQ(std::get<std::string>(bytes), m_resultBytes);
    m_wrongDownloadIdentity = true;
    bytes = client.Download(admitted.job, m_implementation, std::get<JobSnapshot>(status), Deadline());
    ASSERT_TRUE(std::holds_alternative<CalculationError>(bytes));
    EXPECT_EQ(std::get<CalculationError>(bytes).code, CalculationErrorCode::kProtocol);
    EXPECT_EQ(m_submissions.load(), 1);
}
TEST_F(AcousticSdkTransportTest, DefinitiveCapacityRejectionNeverRetriesOrClaimsRunning)
{
    m_rejectCapacity = true;
    DcpJobClient client(m_options);
    const auto output = client.Submit(m_implementation, "task-1", {}, 1024, Deadline());
    if (!output.failure.has_value()) {
        FAIL() << "预期失败回执缺失";
        return;
    }
    EXPECT_EQ(output.failure->code, CalculationErrorCode::kCapacity);
    EXPECT_FALSE(output.job.executionMayContinue);
    EXPECT_TRUE(output.job.jobId.empty());
    EXPECT_EQ(m_submissions.load(), 1);
}
TEST_F(AcousticSdkTransportTest, LostAcknowledgementAndConflictingIdentityRemainUncertainWithoutRetry)
{
    m_lostAcknowledgement = true;
    DcpJobClient client(m_options);
    auto output = client.Submit(m_implementation, "task-1", {}, 1024, Deadline());
    if (!output.failure.has_value()) {
        FAIL() << "预期失败回执缺失";
        return;
    }
    EXPECT_TRUE(output.job.executionMayContinue);
    EXPECT_EQ(m_submissions.load(), 1);
    m_lostAcknowledgement = false;
    m_wrongAcknowledgement = true;
    output = client.Submit(m_implementation, "task-1", {}, 1024, Deadline());
    if (!output.failure.has_value()) {
        FAIL() << "预期失败回执缺失";
        return;
    }
    EXPECT_EQ(output.failure->code, CalculationErrorCode::kProtocol);
    EXPECT_EQ(output.job.jobId, m_jobId);
    EXPECT_TRUE(output.job.executionMayContinue);
    EXPECT_EQ(m_submissions.load(), 2);
}
TEST_F(AcousticSdkTransportTest, FailedExpiredAndMismatchedStatusPreserveTheirDifferentMeanings)
{
    DcpJobClient client(m_options);
    auto admitted = client.Submit(m_implementation, "task-1", {}, 1024, Deadline());
    ASSERT_FALSE(admitted.failure);
    m_remoteFailure = true;
    auto status = client.Poll(admitted.job, m_implementation, Deadline());
    ASSERT_TRUE(std::holds_alternative<JobSnapshot>(status));
    const auto& failure = std::get<JobSnapshot>(status).failure;
    if (!failure.has_value()) {
        FAIL() << "预期失败回执缺失";
        return;
    }
    EXPECT_EQ(failure->externalCode, 17);
    EXPECT_EQ(failure->diagnostics, "独立诊断");
    EXPECT_FALSE(admitted.job.executionMayContinue);
    m_remoteFailure = false;
    m_expired = true;
    status = client.Poll(admitted.job, m_implementation, Deadline());
    ASSERT_TRUE(std::holds_alternative<CalculationError>(status));
    EXPECT_EQ(std::get<CalculationError>(status).code, CalculationErrorCode::kResultExpired);
    EXPECT_EQ(admitted.job.state, RemoteJobState::kSucceeded);
    m_wrongStatusIdentity = true;
    status = client.Poll(admitted.job, m_implementation, Deadline());
    ASSERT_TRUE(std::holds_alternative<CalculationError>(status));
    EXPECT_EQ(std::get<CalculationError>(status).code, CalculationErrorCode::kProtocol);
}
TEST_F(AcousticSdkTransportTest, DiscoveryWaitIsBoundedByTotalDeadlineWithoutRetry)
{
    m_discoveryDelayMs = 200;
    DcpJobClient client(m_options);
    const auto output = client.Discover(std::chrono::steady_clock::now() + 30ms);
    ASSERT_TRUE(std::holds_alternative<CalculationError>(output));
    EXPECT_EQ(std::get<CalculationError>(output).code, CalculationErrorCode::kTimeout);
    EXPECT_EQ(m_discoveries.load(), 1);
}
TEST_F(AcousticSdkTransportTest, DeadlineBeforeSubmissionPerformsNoIoAndRunningDoesNotMeanStopped)
{
    DcpJobClient client(m_options);
    const auto elapsed = client.Submit(m_implementation, "task-1", {}, 1024, std::chrono::steady_clock::now() - 1ms);
    if (!elapsed.failure.has_value()) {
        FAIL() << "预期失败回执缺失";
        return;
    }
    EXPECT_EQ(elapsed.failure->code, CalculationErrorCode::kTimeout);
    EXPECT_FALSE(elapsed.job.executionMayContinue);
    EXPECT_EQ(m_submissions.load(), 0);
    m_running = true;
    auto admitted = client.Submit(m_implementation, "task-1", {}, 1024, Deadline());
    ASSERT_FALSE(admitted.failure);
    const auto status = client.Poll(admitted.job, m_implementation, Deadline());
    ASSERT_TRUE(std::holds_alternative<JobSnapshot>(status));
    EXPECT_EQ(std::get<JobSnapshot>(status).state, RemoteJobState::kAccepted);
}

TEST_F(AcousticSdkTransportTest, PublicCalculateStopsAtDeadlineWithNoLateUserCallbackOrRetry)
{
    const std::filesystem::path root(DCP_ENVIRONMENT_DATA_DIRECTORY);
    if (!std::filesystem::exists(root / "sp_1.nc") || !std::filesystem::exists(root / "GEBCO_2026.nc")) {
        GTEST_SKIP() << "大型环境数据未配置";
    }
    m_running = true;
    m_options.timeout = 200ms;
    m_options.maxInFlight = 1;
    AcousticClient client(m_options);
    TlRequest request;
    request.longitudeDeg = 150.0;
    request.latitudeDeg = 30.0;
    request.frequencyHz = 500.0;
    request.sourceDepthM = 100.0;
    request.bearingsDeg = {90.0, 0.0};
    request.maxRangeM = 5000.0;
    request.rangeStepM = 500.0;
    request.depthStepM = 200.0;
    request.environment.soundSpeed.path = (root / "sp_1.nc").string();
    request.environment.soundSpeed.datasetId = "direct-sp-1";
    request.environment.bathymetry.path = (root / "GEBCO_2026.nc").string();
    request.environment.bathymetry.datasetId = "gebco-2026";
    request.environment.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}};
    std::size_t callbacks = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto outcome = client.Calculate(request, [&](const Progress&) { ++callbacks; });
    EXPECT_LT(std::chrono::steady_clock::now() - start, 800ms);
    ASSERT_TRUE(std::holds_alternative<CalculationError>(outcome));
    const auto& error = std::get<CalculationError>(outcome);
    EXPECT_EQ(error.code, CalculationErrorCode::kTimeout);
    EXPECT_TRUE(error.executionMayContinue);
    ASSERT_EQ(error.jobs.size(), 1U);
    EXPECT_EQ(error.jobs.front().jobId, m_jobId);
    EXPECT_EQ(m_submissions.load(), 1);
    const auto callbacksAtReturn = callbacks;
    std::this_thread::sleep_for(30ms);
    EXPECT_EQ(callbacks, callbacksAtReturn);
}
}  // namespace
