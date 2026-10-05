#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include "Identity/Uuid.h"
#include "PortUtils.h"
#include "Protocol/Acoustic/SectionCodec.h"
#include "acoustic/CalculationPlan.h"
#include "acoustic/EnvironmentTestSupport.h"
#include "acoustic/MessageTestSupport.h"
#include "acoustic/Preparation/AcousticEnvironmentPreparer.h"
#include "acoustic/TlSolver.h"
#include "dcp/acoustic/AcousticClient.h"
#include "master/App/MasterApp.h"
#include "plugins/Builtin/acoustic_tl/AcousticTlExecutor.h"
#include "worker/App/WorkerApp.h"

namespace {
using namespace dcp;
using namespace dcp::acoustic;
using namespace std::chrono_literals;
class PluginChild final
{
public:
    ~PluginChild() { Stop(); }
    bool Start(std::vector<std::string> arguments)
    {
        std::vector<char*> argv;
        for (auto& argument : arguments) {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        return posix_spawn(&m_pid, argv[0], nullptr, nullptr, argv.data(), environ) == 0;
    }
    pid_t GetPid() const { return m_pid; }
    void Stop()
    {
        if (m_pid <= 0) {
            return;
        }
        kill(m_pid, SIGTERM);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            int status = 0;
            const auto ended = waitpid(m_pid, &status, WNOHANG);
            if (ended == m_pid) {
                EXPECT_TRUE(WIFEXITED(status));
                if (WIFEXITED(status)) {
                    EXPECT_EQ(WEXITSTATUS(status), 0);
                }
                m_pid = -1;
                return;
            }
            if (ended < 0 && errno != EINTR) {
                m_pid = -1;
                return;
            }
            std::this_thread::sleep_for(5ms);
        }
        ADD_FAILURE() << "内置声场进程未按期排空";
        kill(m_pid, SIGKILL);
        while (waitpid(m_pid, nullptr, 0) < 0 && errno == EINTR) {
        }
        m_pid = -1;
    }

private:
    pid_t m_pid = -1;
};
std::string BinaryDigest()
{
    std::ifstream stream(DCP_ACOUSTIC_TL_PATH, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("内置插件程序不存在");
    }
    const std::string contents((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int count = 0;
    if (EVP_Digest(contents.data(), contents.size(), digest.data(), &count, EVP_sha256(), nullptr) != 1 ||
        count != 32) {
        throw std::runtime_error("无法核对内置插件文件摘要");
    }
    constexpr std::string_view kHex = "0123456789abcdef";
    std::string value;
    for (unsigned int index = 0; index < count; ++index) {
        value.push_back(kHex[digest[index] >> 4]);
        value.push_back(kHex[digest[index] & 15]);
    }
    return value;
}
struct Download
{
    nlohmann::json terminal;
    httplib::Response response;
};
class AcousticTlEndToEndTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_root = std::filesystem::temp_directory_path() / ("dcp-acoustic-e2e-" + GenerateUuidV4());
        std::filesystem::create_directories(m_root);
        m_database = m_root / "plugin.db";
        m_descriptor = plugin::AcousticTlDescriptor(BinaryDigest());
        sqlite3* raw = nullptr;
        const auto opened = sqlite3_open(m_database.c_str(), &raw);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
        ASSERT_EQ(opened, SQLITE_OK);
        std::ifstream schemaFile(DCP_PLUGIN_SCHEMA_PATH);
        ASSERT_TRUE(schemaFile);
        const std::string schema((std::istreambuf_iterator<char>(schemaFile)), std::istreambuf_iterator<char>());
        ASSERT_EQ(sqlite3_exec(database.get(), schema.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
        const auto sql =
            "INSERT INTO plugin VALUES('dcp.acoustic_tl','内置 TL','builtin','',1);"
            "INSERT INTO plugin_release VALUES('dcp.acoustic_tl','" +
            m_descriptor.version + "','" + m_descriptor.packageDigest + "',NULL,NULL,1);";
        ASSERT_EQ(sqlite3_exec(database.get(), sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
        MasterAppOptions options;
        options.port = test::AllocateAvailablePort();
        options.workerControlPort = test::AllocateAvailablePort();
        m_httpPort = options.port;
        options.masterConfig.runtimeDb.dbPath = m_root / "runtime.db";
        options.masterConfig.resultStore.directory = m_root / "results";
        options.masterConfig.resultStore.minFreeBytes = 0;
        options.masterConfig.jobRegistry.resultRetention = 60s;
        m_master = std::make_unique<MasterApp>(options);
        ASSERT_TRUE(m_master->Start());
        WorkerApp::Options workerOptions;
        workerOptions.masterControlAddress = "127.0.0.1:" + std::to_string(options.workerControlPort);
        workerOptions.workerEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        workerOptions.masterSession.heartbeatInterval = 10ms;
        m_workerEndpoint = workerOptions.workerEndpoint;
        m_worker = std::make_unique<WorkerApp>(workerOptions);
        ASSERT_TRUE(m_worker->Start());
        std::ifstream fixture(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
        ASSERT_TRUE(fixture);
        fixture >> m_reference;
        ASSERT_NO_FATAL_FAILURE(StartChild());
        ASSERT_TRUE(WaitForRelease());
    }
    void TearDown() override
    {
        for (auto& child : m_children) {
            child->Stop();
        }
        m_children.clear();
        if (m_worker) {
            m_worker->Stop();
            m_worker.reset();
        }
        if (m_master) {
            m_master->Stop();
            m_master.reset();
        }
        std::error_code failure;
        std::filesystem::remove_all(m_root, failure);
        EXPECT_FALSE(failure) << failure.message();
    }
    void StartChild()
    {
        auto child = std::make_unique<PluginChild>();
        const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        const auto index = m_children.size();
        ASSERT_TRUE(child->Start(
            {DCP_ACOUSTIC_TL_PATH, "--plugin_db=" + m_database.string(), "--listen_endpoint=" + endpoint,
             "--advertise_endpoint=" + endpoint, "--worker_endpoint=" + m_workerEndpoint,
             "--instance_name=acoustic-" + std::to_string(index),
             "--log_file=" + (m_root / ("acoustic-" + std::to_string(index) + ".log")).string()}
        ));
        m_children.push_back(std::move(child));
    }
    bool WaitForRelease() const
    {
        httplib::Client client("127.0.0.1", m_httpPort);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Get("/api/dcp/v2/plugins/dcp.acoustic_tl");
            if (response && response->status == 200) {
                const auto descriptor = nlohmann::json::parse(response->body).at("releases").at(0);
                EXPECT_EQ(descriptor.at("source"), "builtin");
                EXPECT_EQ(descriptor.at("adapter"), "");
                EXPECT_EQ(descriptor.at("package_digest"), m_descriptor.packageDigest);
                return true;
            }
            std::this_thread::sleep_for(10ms);
        }
        return false;
    }
    SectionTaskMessage Task(std::size_t index = 0) const
    {
        auto task = test_support::TaskFromReference(m_reference.at("input"));
        task.identity.taskId = "actual-section-" + std::to_string(index);
        task.identity.sectionIndex = index;
        return task;
    }
    Download Calculate(
        SectionTaskMessage task, std::size_t budget = 1024 * 1024, std::chrono::milliseconds timeout = 20s
    ) const
    {
        const auto bytes = SectionCodec::EncodeTask(task.identity, task.preparation, task.input);
        if (!std::holds_alternative<std::string>(bytes)) {
            throw std::runtime_error("测试任务编码失败");
        }
        httplib::Client client("127.0.0.1", m_httpPort);
        client.set_read_timeout(10, 0);
        httplib::Headers headers{
            {"DCP-Plugin-Version", m_descriptor.version},
            {"DCP-Package-Digest", m_descriptor.packageDigest},
            {"DCP-Operation", std::string(kTlOperation)},
            {"DCP-Input-Schema", std::string(kSectionTaskSchema)},
            {"DCP-Input-Schema-Version", "1"},
            {"DCP-Request-Id", GenerateUuidV4()},
            {"DCP-Timeout-Ms", std::to_string(timeout.count())},
            {"DCP-Max-Result-Bytes", std::to_string(budget)}
        };
        const auto response = client.Post(
            "/api/dcp/v2/plugins/dcp.acoustic_tl/jobs", headers, std::get<std::string>(bytes), "application/x-protobuf"
        );
        if (!response || response->status != 202) {
            throw std::runtime_error("声场 Job 未接纳：" + (response ? response->body : "HTTP 连接失败"));
        }
        const auto admitted = nlohmann::json::parse(response->body);
        const auto deadline = std::chrono::steady_clock::now() + timeout + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto polled = client.Get(admitted.at("status_url").get<std::string>());
            if (polled && polled->status == 200) {
                auto status = nlohmann::json::parse(polled->body);
                const auto state = status.at("state").get<std::string>();
                if (state == "succeeded" || state == "failed" || state == "timed_out") {
                    const auto download = client.Get(admitted.at("result_url").get<std::string>());
                    if (!download) {
                        throw std::runtime_error("声场结果下载连接失败");
                    }
                    return {std::move(status), *download};
                }
            }
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error("声场测试等待结果超过期限");
    }
    std::filesystem::path m_root;
    std::filesystem::path m_database;
    PluginDescriptor m_descriptor;
    std::unique_ptr<MasterApp> m_master;
    std::unique_ptr<WorkerApp> m_worker;
    std::vector<std::unique_ptr<PluginChild>> m_children;
    std::string m_workerEndpoint;
    int m_httpPort = 0;
    nlohmann::json m_reference;
};
TEST_F(AcousticTlEndToEndTest, FormalHttpTwoRpcHopsReturnExactOriginalTlAndActualInstance)
{
    const auto task = Task();
    const auto output = Calculate(task);
    ASSERT_EQ(output.terminal.at("state"), "succeeded") << output.terminal.dump();
    ASSERT_EQ(output.response.status, 200);
    EXPECT_EQ(output.response.get_header_value("Content-Type"), "application/x-protobuf");
    const auto instance = output.response.get_header_value("DCP-Plugin-Instance-Id");
    EXPECT_TRUE(IsValidUuid(instance));
    EXPECT_EQ(output.terminal.at("execution_receipt").at("plugin_instance_id"), instance);
    const auto result = SectionCodec::DecodeResult(output.response.body);
    ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(result));
    const auto& section = std::get<SectionResultMessage>(result);
    EXPECT_EQ(section.identity.taskId, task.identity.taskId);
    EXPECT_EQ(section.output.field.tlDb, m_reference.at("expected").at("tlDb").get<std::vector<double>>());
    EXPECT_EQ(section.output.field.rangeM, m_reference.at("expected").at("rangeM").get<std::vector<double>>());
    EXPECT_EQ(section.output.field.depthM, m_reference.at("expected").at("depthM").get<std::vector<double>>());
    EXPECT_FALSE(output.terminal.contains("result"));
}
TEST_F(AcousticTlEndToEndTest, PchipRequestsKeepPluginAliveForSubsequentOrdinaryCalculation)
{
    std::string instance;
    for (const std::size_t count : {3U, 4U}) {
        auto task = Task(count);
        task.input.solver.soundSpeedInterpolation = SoundSpeedInterpolation::kPchip;
        auto& sound = task.input.medium.soundSpeed;
        sound.depthM.resize(count);
        sound.speedMps.assign(count, 1500.0);
        for (std::size_t index = 0; index < count; ++index) {
            sound.depthM[index] = 1000.0 * static_cast<double>(index) / static_cast<double>(count - 1);
        }
        const auto output = Calculate(std::move(task));
        ASSERT_EQ(output.terminal.at("state"), "succeeded") << output.terminal.dump();
        ASSERT_EQ(output.response.status, 200);
        const auto decoded = SectionCodec::DecodeResult(output.response.body);
        ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(decoded));
        const auto& field = std::get<SectionResultMessage>(decoded).output.field;
        EXPECT_EQ(field.effectiveParameters.soundSpeedInterpolation, SoundSpeedInterpolation::kPchip);
        EXPECT_TRUE(std::all_of(field.tlDb.begin(), field.tlDb.end(), [](double value) { return std::isfinite(value); })
        );
        const auto current = output.response.get_header_value("DCP-Plugin-Instance-Id");
        if (instance.empty()) {
            instance = current;
        }
        EXPECT_EQ(current, instance);
    }
    const auto ordinary = Calculate(Task(7));
    ASSERT_EQ(ordinary.terminal.at("state"), "succeeded") << ordinary.terminal.dump();
    EXPECT_EQ(ordinary.response.get_header_value("DCP-Plugin-Instance-Id"), instance);
}
TEST_F(AcousticTlEndToEndTest, InvalidPhysicalSourceAndInsufficientResultBudgetNeverReturnSuccess)
{
    auto task = Task();
    task.input.sourceDepthM = 2000.0;
    const auto invalid = Calculate(task);
    EXPECT_EQ(invalid.terminal.at("state"), "failed");
    EXPECT_EQ(invalid.response.status, 409);
    const auto limited = Calculate(Task(1), 1);
    EXPECT_EQ(limited.terminal.at("state"), "failed");
    EXPECT_EQ(limited.response.status, 409);
}
TEST_F(AcousticTlEndToEndTest, MultipleActualPluginProcessesPreserveOutOfOrderSectionAssociation)
{
    ASSERT_NO_FATAL_FAILURE(StartChild());
    // 第二个实例通过正式注册和报告传播；随后并发请求可落到不同实例。
    std::this_thread::sleep_for(200ms);
    auto first = std::async(std::launch::async, [this] { return Calculate(Task(1)); });
    auto second = std::async(std::launch::async, [this] { return Calculate(Task(2)); });
    const auto a = first.get();
    const auto b = second.get();
    ASSERT_EQ(a.response.status, 200) << a.terminal.dump();
    ASSERT_EQ(b.response.status, 200) << b.terminal.dump();
    const auto decodedA = SectionCodec::DecodeResult(a.response.body);
    const auto decodedB = SectionCodec::DecodeResult(b.response.body);
    ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(decodedA));
    ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(decodedB));
    EXPECT_EQ(std::get<SectionResultMessage>(decodedA).identity.sectionIndex, 1U);
    EXPECT_EQ(std::get<SectionResultMessage>(decodedB).identity.sectionIndex, 2U);
    EXPECT_EQ(
        std::get<SectionResultMessage>(decodedA).output.field.tlDb,
        std::get<SectionResultMessage>(decodedB).output.field.tlDb
    );
    EXPECT_NE(
        a.response.get_header_value("DCP-Plugin-Instance-Id"), b.response.get_header_value("DCP-Plugin-Instance-Id")
    );
}

TlRequest RealSdkRequest()
{
    const std::filesystem::path root(DCP_ENVIRONMENT_DATA_DIRECTORY);
    TlRequest request;
    request.calculation.longitudeDeg = 150.0;
    request.calculation.latitudeDeg = 30.0;
    request.calculation.frequencyHz = 500.0;
    request.calculation.sources = dcp::acoustic::SingleSource{100.0};
    request.calculation.bearingsDeg = {90.0, 0.0, 90.0};
    request.calculation.maxRangeM = 5000.0;
    request.calculation.rangeStepM = 500.0;
    request.calculation.depthStepM = 200.0;
    request.calculation.solver.rayCount = 31;
    request.environment.soundSpeed.path = (root / "sp_1.nc").string();
    request.environment.soundSpeed.datasetId = "direct-sp-1";
    request.environment.bathymetry.path = (root / "GEBCO_2026.nc").string();
    request.environment.bathymetry.datasetId = "gebco-2026";
    request.environment.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}};
    return request;
}
TlRequest SyntheticSdkRequest(const dcp::test::AcousticEnvironmentFixture& environment)
{
    auto request = RealSdkRequest();
    request.environment = environment.Options();
    return request;
}
SectionField LocalSection(const TlRequest& request, std::size_t index, double depth)
{
    environment::EnvironmentReader reader;
    auto planned = PlanCalculation(request.calculation);
    if (const auto* failure = std::get_if<InputFailure>(&planned)) {
        throw std::runtime_error(failure->message);
    }
    auto created = AcousticEnvironmentPreparer::Create(reader, request.environment, std::get<CalculationPlan>(planned));
    if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
        throw std::runtime_error(failure->message);
    }
    auto preparation = std::get<AcousticEnvironmentPreparer>(created).Prepare(request.calculation.bearingsDeg[index]);
    if (const auto* failure = std::get_if<PreparationFailure>(&preparation)) {
        throw std::runtime_error(failure->message);
    }
    auto prepared = std::get<PreparedSection>(std::move(preparation));
    prepared.input.sourceDepthM = depth;
    auto output = TlSolver::Solve(std::move(prepared.input));
    if (const auto* failure = std::get_if<SolverFailure>(&output)) {
        throw std::runtime_error(failure->message);
    }
    return std::get<SectionField>(std::move(output));
}
TEST_F(AcousticTlEndToEndTest, SdkUsesFormalJobsAndReturnsOwnedResultsInRequestedOrder)
{
    dcp::test::AcousticEnvironmentFixture environment;
    const auto request = SyntheticSdkRequest(environment);
    ClientOptions options;
    options.endpoint = "http://localhost:" + std::to_string(m_httpPort);
    options.maxInFlight = 2;
    CalculateOutcome output;
    std::size_t callbacks = 0;
    std::size_t lastCompleted = 0;
    const auto caller = std::this_thread::get_id();
    {
        AcousticClient client(options);
        output = client.Calculate(request, [&](const Progress& progress) {
            EXPECT_EQ(std::this_thread::get_id(), caller);
            EXPECT_EQ(progress.totalTasks, 3U);
            EXPECT_GE(progress.completedTasks, lastCompleted);
            lastCompleted = progress.completedTasks;
            const auto reentry = client.Calculate(request);
            ASSERT_TRUE(std::holds_alternative<CalculationError>(reentry));
            EXPECT_EQ(std::get<CalculationError>(reentry).code, CalculationErrorCode::kBusy);
            ++callbacks;
        });
    }
    ASSERT_TRUE(std::holds_alternative<TlResult>(output))
        << (std::get_if<CalculationError>(&output) ? std::get<CalculationError>(output).message : "");
    const auto& result = std::get<TlResult>(output);
    EXPECT_EQ(result.implementation.packageDigest, m_descriptor.packageDigest);
    ASSERT_EQ(result.sections.size(), 3U);
    for (std::size_t index = 0; index < result.sections.size(); ++index) {
        const auto reference =
            LocalSection(request, index, std::get<SingleSource>(request.calculation.sources).sourceDepthM);
        EXPECT_EQ(result.sections[index].bearingDeg, request.calculation.bearingsDeg[index]);
        EXPECT_EQ(result.sections[index].tlDb, reference.tlDb);
        EXPECT_EQ(result.sections[index].rangeM, reference.rangeM);
        EXPECT_EQ(result.sections[index].depthM, reference.depthM);
        EXPECT_EQ(result.sections[index].minTlDb, reference.minTlDb);
    }
    EXPECT_EQ(result.sections[0].tlDb, result.sections[2].tlDb);
    EXPECT_EQ(lastCompleted, 3U);
    const auto finishedCallbacks = callbacks;
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(callbacks, finishedCallbacks);
}
TEST_F(AcousticTlEndToEndTest, SdkSingleLeavesObservationUnusedAndReportsPreparationWarnings)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto request = SyntheticSdkRequest(environment);
    request.calculation.bearingsDeg.resize(1);
    const auto reference = LocalSection(request, 0, std::get<SingleSource>(request.calculation.sources).sourceDepthM);
    request.environment.observation = SoundSpeedObservation{{0.0, 100.0, 200.0}, {1480.0, 1490.0, 1500.0}, 3000.0, 0.7};
    // 单源不使用该观测；超过观测支持数量也不应触发复制、校验或修正。
    request.environment.observation->speedMps.assign(65537, 1480.0);
    ClientOptions options;
    options.endpoint = "http://127.0.0.1:" + std::to_string(m_httpPort);
    AcousticClient client(options);
    const auto outcome = client.Calculate(request);
    ASSERT_TRUE(std::holds_alternative<TlResult>(outcome))
        << (std::get_if<CalculationError>(&outcome) ? std::get<CalculationError>(outcome).message : "");
    const auto& result = std::get<TlResult>(outcome).sections.front();
    EXPECT_EQ(result.tlDb, reference.tlDb);
    EXPECT_FALSE(result.provenance.front().observationsApplied);
    EXPECT_NE(
        std::find(result.warnings.begin(), result.warnings.end(), "单源模式未应用观测修正"), result.warnings.end()
    );
}
TEST_F(AcousticTlEndToEndTest, IndependentSdkObjectsCalculateConcurrentlyWithOwnedCallbacks)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto first = SyntheticSdkRequest(environment);
    first.calculation.bearingsDeg.resize(1);
    auto second = first;
    second.calculation.frequencyHz = 600.0;
    std::get<SingleSource>(second.calculation.sources).sourceDepthM += 100.0;
    ClientOptions options;
    options.endpoint = "http://127.0.0.1:" + std::to_string(m_httpPort);
    options.maxInFlight = 1;
    std::promise<void> start;
    const auto ready = start.get_future().share();
    const auto launch = [&](TlRequest request) {
        return std::async(std::launch::async, [request = std::move(request), options, ready] {
            AcousticClient client(options);
            const auto caller = std::this_thread::get_id();
            bool callbacksOwned = true;
            ready.wait();
            auto result = client.Calculate(request, [&](const Progress&) {
                callbacksOwned = callbacksOwned && std::this_thread::get_id() == caller;
            });
            return std::make_pair(std::move(result), callbacksOwned);
        });
    };
    auto firstFuture = launch(first);
    auto secondFuture = launch(second);
    start.set_value();
    auto firstOutput = firstFuture.get();
    auto secondOutput = secondFuture.get();
    ASSERT_TRUE(std::holds_alternative<TlResult>(firstOutput.first));
    ASSERT_TRUE(std::holds_alternative<TlResult>(secondOutput.first));
    EXPECT_TRUE(firstOutput.second);
    EXPECT_TRUE(secondOutput.second);
    const auto& firstResult = std::get<TlResult>(firstOutput.first);
    const auto& secondResult = std::get<TlResult>(secondOutput.first);
    ASSERT_EQ(firstResult.sections.size(), 1U);
    ASSERT_EQ(secondResult.sections.size(), 1U);
    EXPECT_EQ(
        firstResult.sections.front().tlDb,
        LocalSection(first, 0, std::get<SingleSource>(first.calculation.sources).sourceDepthM).tlDb
    );
    EXPECT_EQ(
        secondResult.sections.front().tlDb,
        LocalSection(second, 0, std::get<SingleSource>(second.calculation.sources).sourceDepthM).tlDb
    );
    EXPECT_EQ(firstResult.sections.front().frequencyHz, first.calculation.frequencyHz);
    EXPECT_EQ(secondResult.sections.front().frequencyHz, second.calculation.frequencyHz);
    EXPECT_NE(firstResult.calculationId, secondResult.calculationId);
}

TEST_F(AcousticTlEndToEndTest, SdkActAndMixPreservePairingWithArrayAndObservation)
{
    dcp::test::AcousticEnvironmentFixture environment;
    auto request = SyntheticSdkRequest(environment);
    request.calculation.bearingsDeg = {90.0};
    request.calculation.solver.verticalArray.enabled = true;
    request.calculation.solver.verticalArray.elementCount = 5;
    request.environment.observation = SoundSpeedObservation{{0.0, 100.0, 200.0}, {1500.0, 1501.0, 1502.0}, 3000.0, 0.7};
    request.calculation.sources = ActSources{100.0, 150.0};
    const auto transmit = LocalSection(request, 0, std::get<ActSources>(request.calculation.sources).transmitDepthM);
    const auto receive = LocalSection(request, 0, std::get<ActSources>(request.calculation.sources).receiveDepthM);
    std::vector<double> expected(transmit.tlDb.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        expected[index] = (transmit.tlDb[index] + receive.tlDb[index]) / 2.0;
    }
    ClientOptions options;
    options.endpoint = "http://127.0.0.1:" + std::to_string(m_httpPort);
    AcousticClient client(options);
    for (auto mode : {CalculationMode::kAct, CalculationMode::kMix}) {
        if (mode == CalculationMode::kAct) {
            request.calculation.sources = ActSources{100.0, 150.0};
        } else {
            request.calculation.sources = MixSources{100.0, 150.0};
        }
        const auto outcome = client.Calculate(request);
        ASSERT_TRUE(std::holds_alternative<TlResult>(outcome))
            << (std::get_if<CalculationError>(&outcome) ? std::get<CalculationError>(outcome).message : "");
        const auto& result = std::get<TlResult>(outcome);
        ASSERT_EQ(result.sections.size(), 1U);
        EXPECT_EQ(result.sections.front().tlDb, expected);
        EXPECT_EQ(result.sections.front().sourceDepthsM, (std::vector<double>{100.0, 150.0}));
        EXPECT_TRUE(result.sections.front().provenance.front().observationsApplied);
        EXPECT_EQ(result.sections.front().effectiveParameters.size(), 2U);
        EXPECT_EQ(result.sections.front().effectiveParameters.front().fieldMode, FieldMode::kCoherent);
    }
}
TEST_F(AcousticTlEndToEndTest, SdkCallbackFailureStopsDispatchDrainsAndAllowsNextCall)
{
    dcp::test::AcousticEnvironmentFixture environment;
    const auto request = SyntheticSdkRequest(environment);
    ClientOptions options;
    options.endpoint = "http://127.0.0.1:" + std::to_string(m_httpPort);
    options.maxInFlight = 2;
    AcousticClient client(options);
    const auto failed = client.Calculate(request, [](const Progress& progress) {
        if (progress.completedTasks > 0) {
            throw std::runtime_error("注入用户回调异常");
        }
    });
    ASSERT_TRUE(std::holds_alternative<CalculationError>(failed));
    const auto& error = std::get<CalculationError>(failed);
    EXPECT_EQ(error.code, CalculationErrorCode::kCallbackFailed);
    EXPECT_EQ(error.jobs.size(), 2U);
    EXPECT_FALSE(error.executionMayContinue);
    for (const auto& job : error.jobs) {
        EXPECT_EQ(job.state, RemoteJobState::kSucceeded);
    }
    auto next = request;
    next.calculation.bearingsDeg.resize(1);
    EXPECT_TRUE(std::holds_alternative<TlResult>(client.Calculate(next)));
}
TEST_F(AcousticTlEndToEndTest, SdkRejectsOutputBudgetAndInvalidOptionsBeforeSubmitting)
{
    dcp::test::AcousticEnvironmentFixture environment;
    const auto request = SyntheticSdkRequest(environment);
    ClientOptions options;
    options.endpoint = "http://127.0.0.1:" + std::to_string(m_httpPort);
    options.maxResultBytes = 100;
    AcousticClient limited(options);
    const auto output = limited.Calculate(request);
    ASSERT_TRUE(std::holds_alternative<CalculationError>(output));
    EXPECT_EQ(std::get<CalculationError>(output).code, CalculationErrorCode::kCapacity);
    EXPECT_TRUE(std::get<CalculationError>(output).jobs.empty());
    options.endpoint = "http://example.test:80";
    AcousticClient invalid(options);
    const auto bad = invalid.Calculate(request);
    ASSERT_TRUE(std::holds_alternative<CalculationError>(bad));
    EXPECT_EQ(std::get<CalculationError>(bad).code, CalculationErrorCode::kConfiguration);
}

std::size_t HighWaterKiB(pid_t pid)
{
    std::ifstream status("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.compare(0, 6, "VmHWM:") == 0) {
            return std::stoull(line.substr(6));
        }
    }
    throw std::runtime_error("无法读取测试进程内存峰值");
}
// 真实环境、ACT 配对和四任务窗口的容量证据；单独运行以区分累计峰值。
TEST_F(AcousticTlEndToEndTest, DISABLED_ReportsSdkWindowWithRealEnvironment)
{
    auto request = RealSdkRequest();
    ASSERT_TRUE(std::filesystem::is_regular_file(request.environment.soundSpeed.path))
        << "显式真实数据验收缺少声速文件";
    ASSERT_TRUE(std::filesystem::is_regular_file(request.environment.bathymetry.path))
        << "显式真实数据验收缺少地形文件";
    ASSERT_GT(std::filesystem::file_size(request.environment.soundSpeed.path), 0U);
    ASSERT_GT(std::filesystem::file_size(request.environment.bathymetry.path), 0U);
    request.calculation.bearingsDeg = {30.0, 60.0, 90.0, 120.0, 150.0};
    request.calculation.sources = ActSources{100.0, 350.0};
    request.calculation.maxRangeM = 20000.0;
    request.calculation.rangeStepM = 20.0;
    request.calculation.depthStepM = 20.0;
    request.calculation.solver.rayCount = 31;
    request.calculation.solver.stepM = 20.0;
    ClientOptions options;
    options.endpoint = "http://127.0.0.1:" + std::to_string(m_httpPort);
    options.maxInFlight = 4;
    options.maxResultBytes = 64 * 1024 * 1024;
    httplib::Client metrics("127.0.0.1", m_httpPort);
    std::size_t peakReserved = 0;
    std::size_t peakUsed = 0;
    AcousticClient client(options);
    const auto before = HighWaterKiB(getpid());
    const auto start = std::chrono::steady_clock::now();
    const auto output = client.Calculate(request, [&](const Progress&) {
        const auto response = metrics.Get("/api/dcp/v2/metrics");
        if (!response || response->status != 200) {
            throw std::runtime_error("容量测量不能读取结果存储指标");
        }
        const auto storage = nlohmann::json::parse(response->body).at("result_store");
        peakReserved = std::max(peakReserved, storage.at("reserved_bytes").get<std::size_t>());
        peakUsed = std::max(peakUsed, storage.at("used_bytes").get<std::size_t>());
    });
    ASSERT_TRUE(std::holds_alternative<TlResult>(output))
        << (std::get_if<CalculationError>(&output) ? std::get<CalculationError>(output).message : "");
    const auto& result = std::get<TlResult>(output);
    ASSERT_EQ(result.sections.size(), 5U);
    std::size_t cells = 0;
    for (const auto& section : result.sections) {
        cells += section.tlDb.size();
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    const nlohmann::json report{
        {"profile", "sdk_act_real_environment_window4"},
        {"tasks", 10},
        {"window", options.maxInFlight},
        {"aggregate_cells", cells},
        {"aggregate_tl_bytes", cells * sizeof(double)},
        {"elapsed_ms", elapsed.count()},
        {"master_worker_sdk_before_hwm_kib", before},
        {"master_worker_sdk_hwm_kib", HighWaterKiB(getpid())},
        {"plugin_hwm_kib", HighWaterKiB(m_children.front()->GetPid())},
        {"sampled_peak_store_reserved_bytes", peakReserved},
        {"sampled_peak_store_used_bytes", peakUsed}
    };
    std::cout << "SDK_CAPACITY " << report.dump() << '\n';
}

// 人工容量证据：单独运行，不将绝对时间阈值作为共享 CI 门禁。
TEST_F(AcousticTlEndToEndTest, DISABLED_ReportsIndependentDeclaredCapacityProfilesThroughFormalBinaryChain)
{
    std::vector<std::pair<std::string, SectionTaskMessage>> profiles;
    profiles.emplace_back("typical", Task(0));
    auto large = Task(1);
    large.input.grid.rangeCount = 1024;
    large.input.grid.depthCount = 256;
    large.input.solver.rayCount = 31;
    profiles.emplace_back("large_grid", large);
    large.input.grid.rangeCount = 2048;
    large.input.grid.depthCount = 1024;
    profiles.emplace_back("max_cells", large);
    auto rays = Task(2);
    rays.input.grid = {0.0, 50.0, 8, 0.0, 150.0, 8};
    rays.input.sourceDepthM = 50.0;
    rays.input.solver.rayCount = 100000;
    rays.input.solver.minLaunchAngleDeg = -1.0;
    rays.input.solver.maxLaunchAngleDeg = 1.0;
    rays.input.solver.stepM = 100.0;
    rays.input.solver.boxRangeM = 1050.0;
    rays.input.solver.boxDepthM = 650.0;
    rays.input.medium.soundSpeed = {{}, {0.0, 650.0}, {1500.0, 1500.0}};
    rays.input.medium.bathymetry = {{}, {150.0}};
    profiles.emplace_back("max_rays_small_grid", rays);
    auto array = Task(3);
    array.input.grid.rangeCount = 11;
    array.input.grid.depthCount = 11;
    array.input.solver.fieldMode = FieldMode::kCoherent;
    array.input.solver.rayCount = 31;
    array.input.solver.verticalArray.enabled = true;
    array.input.solver.verticalArray.elementCount = 64;
    profiles.emplace_back("max_elements_small_grid", array);
    for (auto& [name, task] : profiles) {
        const auto encoded = SectionCodec::EncodeTask(task.identity, task.preparation, task.input);
        ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
        const auto start = std::chrono::steady_clock::now();
        const auto output = Calculate(task, 32 * 1024 * 1024, 90s);
        ASSERT_EQ(output.response.status, 200) << name << output.terminal.dump();
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        auto decoded = SectionCodec::DecodeResult(output.response.body);
        ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(decoded));
        EXPECT_EQ(
            std::get<SectionResultMessage>(decoded).output.field.tlDb.size(),
            task.input.grid.rangeCount * task.input.grid.depthCount
        );
        const nlohmann::json report{
            {"profile", name},
            {"cells", task.input.grid.rangeCount * task.input.grid.depthCount},
            {"rays", task.input.solver.rayCount},
            {"elements", task.input.solver.verticalArray.elementCount},
            {"input_bytes", std::get<std::string>(encoded).size()},
            {"result_bytes", output.response.body.size()},
            {"elapsed_ms", elapsed.count()},
            {"master_worker_client_hwm_kib", HighWaterKiB(getpid())},
            {"plugin_hwm_kib", HighWaterKiB(m_children.front()->GetPid())}
        };
        std::cout << "CAPACITY " << report.dump() << '\n';
    }
}
}  // namespace
