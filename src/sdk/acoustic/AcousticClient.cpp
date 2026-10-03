#include "dcp/acoustic/AcousticClient.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <exception>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>

#include "DcpJobClient.h"
#include "Identity/Uuid.h"
#include "ResultAssembler.h"
#include "TaskPlanner.h"
#include "acoustic/Codec/SectionCodec.h"
#include "acoustic/Preparation/AcousticEnvironmentPreparer.h"

namespace dcp::acoustic {
namespace {
bool ValidEndpoint(const std::string& endpoint)
{
    constexpr std::string_view prefix = "http://";
    if (endpoint.size() > 256 || endpoint.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const auto address = std::string_view(endpoint).substr(prefix.size());
    const auto separator = address.rfind(':');
    if (separator == std::string_view::npos) {
        return false;
    }
    auto host = address.substr(0, separator);
    const auto port = address.substr(separator + 1);
    unsigned number = 0;
    const auto parsed = std::from_chars(port.data(), port.data() + port.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != port.data() + port.size() || number == 0 || number > 65535) {
        return false;
    }
    if (host == "localhost") {
        return true;
    }
    if (host.size() > 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    const std::string text(host);
    std::array<unsigned char, 16> buffer{};
    return inet_pton(AF_INET, text.c_str(), buffer.data()) == 1 ||
           inet_pton(AF_INET6, text.c_str(), buffer.data()) == 1;
}

std::optional<CalculationError> ValidateOptions(const ClientOptions& options)
{
    const bool validId = !options.pluginId.empty() && options.pluginId.size() <= 128 &&
                         std::all_of(options.pluginId.begin(), options.pluginId.end(), [](char character) {
                             return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                                    character == '.' || character == '_' || character == '-';
                         });
    const bool validVersion =
        !options.version || (!options.version->empty() && options.version->size() <= 128 &&
                             std::all_of(options.version->begin(), options.version->end(),
                                         [](unsigned char value) { return value > 32 && value < 127; }));
    const bool validDigest = !options.packageDigest ||
                             (options.packageDigest->size() == 64 &&
                              std::all_of(options.packageDigest->begin(), options.packageDigest->end(), [](char value) {
                                  return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
                              }));
    if (!ValidEndpoint(options.endpoint) || !validId || !validVersion || !validDigest || options.timeout.count() <= 0 ||
        options.timeout > std::chrono::hours(1) || options.requestTimeout.count() <= 0 ||
        options.pollInterval.count() <= 0 || options.pollInterval > std::chrono::seconds(1) ||
        options.maxInFlight == 0 || options.maxInFlight > 16 || options.maxInputBytes == 0 ||
        options.maxInputBytes > kMaxSectionMessageBytes || options.maxBufferedInputBytes < 32768 ||
        options.maxBufferedInputBytes > 1024ULL * 1024 * 1024 || options.maxResultBytes == 0 ||
        options.maxResultBytes > 1024ULL * 1024 * 1024) {
        return CalculationError{CalculationErrorCode::kConfiguration, "SDK 端点、选择条件、期限或容量配置无效"};
    }
    return std::nullopt;
}

CalculationError PreparationError(const PreparationFailure& failure)
{
    if (failure.code == PreparationCode::kCapacity) {
        return {CalculationErrorCode::kCapacity, failure.message};
    }
    if (failure.code == PreparationCode::kInvalidInput) {
        return {CalculationErrorCode::kInvalidArgument, failure.message};
    }
    return {CalculationErrorCode::kDataError, failure.message};
}

std::size_t EnvironmentBytes(const EnvironmentSection& environment)
{
    return sizeof(double) * (environment.soundSpeed.speedMps.size() + environment.soundSpeed.depthM.size() +
                             environment.soundSpeed.rangeM.size() + environment.bathymetry.rangeM.size() +
                             environment.bathymetry.waterDepthM.size() + environment.bottomRangeM.size()) +
           sizeof(BottomMaterial) * environment.bottomMaterials.size() + 32768;
}

struct ActiveJob
{
    std::size_t jobIndex;
    std::size_t taskIndex;
    ExpectedSection expected;
    std::size_t resultBudget;
};

CalculateOutcome RunCalculation(const TlRequest& request, const ClientOptions& options,
                                environment::EnvironmentReader& reader, const ProgressCallback& callback,
                                CalculationDeadline deadline)
{
    if (const auto error = ValidateRequest(request)) {
        return *error;
    }
    std::optional<CalculationError> failure;
    const std::size_t total = request.bearingsDeg.size() * (request.mode == CalculationMode::kSingle ? 1 : 2);
    Progress progress{CalculationStage::kPreparing, total, 0, 0};
    const auto noteFailure = [&](CalculationError error, std::optional<std::size_t> task = std::nullopt) {
        if (!failure) {
            error.failedTaskIndex = task;
            failure = std::move(error);
        }
    };
    const auto reportProgress = [&]() {
        if (!callback || failure) {
            return;
        }
        try {
            callback(progress);
        } catch (const std::exception& error) {
            noteFailure({CalculationErrorCode::kCallbackFailed,
                         std::string("进度回调失败：") + std::string(std::string_view(error.what()).substr(0, 4096))});
        } catch (...) {
            noteFailure({CalculationErrorCode::kCallbackFailed, "进度回调抛出未知异常"});
        }
    };
    reportProgress();
    if (failure) {
        return *failure;
    }
    auto spec = environment::MakeDatasetSpec(request.environment.soundSpeed);
    if (const auto* error = std::get_if<environment::EnvironmentReadFailure>(&spec)) {
        return CalculationError{CalculationErrorCode::kInvalidArgument, error->message};
    }
    auto inspected = reader.Inspect(std::get<environment::DatasetSpec>(spec));
    if (const auto* error = std::get_if<environment::EnvironmentReadFailure>(&inspected)) {
        return CalculationError{CalculationErrorCode::kDataError, error->message};
    }
    const auto& info = std::get<environment::DatasetInfo>(inspected);
    if (info.depthM.empty()) {
        return CalculationError{CalculationErrorCode::kDataError, "所选声速数据没有深度轴"};
    }
    auto planned = PlanTasks(request, info.depthM.back(), options.maxResultBytes);
    if (const auto* error = std::get_if<CalculationError>(&planned)) {
        return *error;
    }
    auto plan = std::get<std::vector<PlannedTask>>(std::move(planned));
    DcpJobClient transport(options);
    auto discovered = transport.Discover(deadline);
    if (const auto* error = std::get_if<CalculationError>(&discovered)) {
        return *error;
    }
    const auto implementation = std::get<ImplementationInfo>(std::move(discovered));
    const std::string calculationId = dcp::GenerateUuidV4();
    AcousticEnvironmentPreparer preparer(reader);
    std::optional<PreparedEnvironment> prepared;
    std::size_t preparedSection = request.bearingsDeg.size();
    std::vector<RemoteJobInfo> jobs;
    std::vector<ActiveJob> active;
    std::vector<SectionResult> results;
    jobs.reserve(plan.size());
    active.reserve(options.maxInFlight);
    results.reserve(plan.size());
    std::vector<std::size_t> completedRoles(request.bearingsDeg.size(), 0);
    std::size_t next = 0;
    progress.stage = CalculationStage::kCalculating;
    while ((!failure && next < plan.size()) || !active.empty()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            noteFailure({CalculationErrorCode::kTimeout, "计算总期限已到达，服务端在途算法可能继续执行"});
            break;
        }
        while (!failure && next < plan.size() && active.size() < options.maxInFlight) {
            const auto& item = plan[next];
            if (!prepared || preparedSection != item.sectionIndex) {
                std::vector<double> depths;
                if (request.mode == CalculationMode::kSingle) {
                    depths = {request.sourceDepthM};
                } else {
                    depths = {request.transmitDepthM, request.receiveDepthM};
                }
                auto outcome = preparer.Prepare({request.longitudeDeg, request.latitudeDeg,
                                                 request.bearingsDeg[item.sectionIndex], request.maxRangeM},
                                                request.environment, request.rangeStepM, request.depthStepM,
                                                request.solver, depths, request.mode != CalculationMode::kSingle);
                if (const auto* error = std::get_if<PreparationFailure>(&outcome)) {
                    noteFailure(PreparationError(*error), next);
                    break;
                }
                prepared = std::get<PreparedEnvironment>(std::move(outcome));
                if (request.mode == CalculationMode::kSingle && request.environment.observation) {
                    prepared->environment.warnings.emplace_back("单源模式未应用观测修正");
                }
                preparedSection = item.sectionIndex;
                if (EnvironmentBytes(prepared->environment) > options.maxBufferedInputBytes / 6) {
                    noteFailure({CalculationErrorCode::kCapacity, "准备、编码和 HTTP 暂存的输入内存预留超过预算"},
                                next);
                    break;
                }
            }
            SectionTask task;
            task.calculationId = calculationId;
            task.taskId = calculationId + "-" + std::to_string(next);
            task.sectionIndex = item.sectionIndex;
            task.sourceRole = item.sourceRole;
            task.sourceDepthM = item.sourceDepthM;
            task.frequencyHz = request.frequencyHz;
            task.bearingDeg = request.bearingsDeg[item.sectionIndex];
            task.grid = prepared->grid;
            task.solver = prepared->solver;
            task.environment = prepared->environment;
            const auto expected = ExpectSection(task);
            auto encoded = SectionCodec::EncodeTask(task);
            task.environment = {};
            if (const auto* error = std::get_if<SectionCodecFailure>(&encoded)) {
                noteFailure({CalculationErrorCode::kInvalidArgument, error->message}, next);
                break;
            }
            auto payload = std::get<std::string>(std::move(encoded));
            if (payload.size() > options.maxInputBytes) {
                noteFailure({CalculationErrorCode::kCapacity, "单断面编码输入超过 SDK 预算"}, next);
                break;
            }
            const std::size_t resultBudget = 8 * (expected.grid.rangeCount * expected.grid.depthCount +
                                                  expected.grid.rangeCount + expected.grid.depthCount) +
                                             32768;
            auto submitted =
                transport.Submit(implementation, expected.taskId, std::move(payload), resultBudget, deadline);
            const auto jobIndex = jobs.size();
            jobs.push_back(std::move(submitted.job));
            if (!jobs.back().jobId.empty()) {
                active.push_back({jobIndex, next, expected, resultBudget});
            }
            if (submitted.failure) {
                noteFailure(std::move(*submitted.failure), next);
            }
            ++next;
            if (next >= plan.size() || plan[next].sectionIndex != preparedSection) {
                prepared.reset();
            }
            reportProgress();
        }
        if (failure) {
            prepared.reset();
        }
        bool finishedAny = false;
        for (std::size_t index = 0; index < active.size();) {
            auto& pending = active[index];
            auto& job = jobs[pending.jobIndex];
            auto queried = transport.Poll(job, implementation, deadline);
            bool finished = false;
            if (const auto* error = std::get_if<CalculationError>(&queried)) {
                noteFailure(*error, pending.taskIndex);
                if (job.state != RemoteJobState::kSucceeded) {
                    job.state = RemoteJobState::kUnknown;
                    job.executionMayContinue = true;
                }
                finished = true;
            } else {
                const auto& snapshot = std::get<JobSnapshot>(queried);
                if (snapshot.failure) {
                    noteFailure(*snapshot.failure, pending.taskIndex);
                    finished = true;
                } else if (snapshot.state == RemoteJobState::kSucceeded) {
                    finished = true;
                    if (!failure && snapshot.resultBytes > pending.resultBudget) {
                        noteFailure({CalculationErrorCode::kCapacity, "断面成功结果超过预留的下载解码预算"},
                                    pending.taskIndex);
                    }
                    if (!failure) {
                        auto downloaded = transport.Download(job, implementation, snapshot, deadline);
                        if (const auto* error = std::get_if<CalculationError>(&downloaded)) {
                            noteFailure(*error, pending.taskIndex);
                        } else {
                            auto decoded = SectionCodec::DecodeResult(std::get<std::string>(downloaded));
                            if (const auto* error = std::get_if<SectionCodecFailure>(&decoded)) {
                                noteFailure({CalculationErrorCode::kProtocol, error->message}, pending.taskIndex);
                            } else {
                                auto result = std::get<SectionResult>(std::move(decoded));
                                if (const auto error = ValidateSectionResult(result, pending.expected)) {
                                    noteFailure(*error, pending.taskIndex);
                                } else {
                                    ++completedRoles[result.sectionIndex];
                                    if (completedRoles[result.sectionIndex] ==
                                        (request.mode == CalculationMode::kSingle ? 1U : 2U)) {
                                        ++progress.completedSections;
                                    }
                                    results.push_back(std::move(result));
                                    ++progress.completedTasks;
                                }
                            }
                        }
                    }
                }
            }
            if (finished) {
                active.erase(active.begin() + static_cast<std::ptrdiff_t>(index));
                finishedAny = true;
                reportProgress();
            } else {
                ++index;
            }
        }
        if (!finishedAny && !active.empty()) {
            std::this_thread::sleep_until(std::min(deadline, std::chrono::steady_clock::now() + options.pollInterval));
        }
    }
    for (const auto& pending : active) {
        auto& job = jobs[pending.jobIndex];
        job.executionMayContinue = true;
    }
    if (!failure && std::chrono::steady_clock::now() >= deadline) {
        noteFailure({CalculationErrorCode::kTimeout, "计算完成后总期限已到达"});
    }
    if (!failure) {
        auto assembled = AssembleResults(calculationId, request.mode, implementation, std::move(results),
                                         request.bearingsDeg.size());
        if (const auto* error = std::get_if<CalculationError>(&assembled)) {
            noteFailure(*error);
        } else {
            progress.stage = CalculationStage::kCompleted;
            progress.completedSections = request.bearingsDeg.size();
            reportProgress();
            if (!failure && std::chrono::steady_clock::now() >= deadline) {
                noteFailure({CalculationErrorCode::kTimeout, "完成回调后总期限已到达"});
            }
            if (!failure) {
                return std::get<TlResult>(std::move(assembled));
            }
        }
    }
    if (!failure) {
        return CalculationError{CalculationErrorCode::kProtocol, "SDK 未得到完整结果或明确失败"};
    }
    auto error = std::move(*failure);
    error.completedTasks = progress.completedTasks;
    error.executionMayContinue =
        error.executionMayContinue ||
        std::any_of(jobs.begin(), jobs.end(), [](const auto& job) { return job.executionMayContinue; });
    error.jobs = std::move(jobs);
    return error;
}
}  // namespace

struct AcousticClient::Impl
{
    explicit Impl(ClientOptions input)
        : options(std::move(input))
        , reader(environment::EnvironmentReaderOptions{
              8, 8 * 1024 * 1024, 65536,
              std::min<std::size_t>(2 * 1024 * 1024, options.maxBufferedInputBytes / sizeof(double) / 6)})
    {
        if (options.endpoint.compare(0, 17, "http://localhost:") == 0) {
            options.endpoint = "http://127.0.0.1:" + options.endpoint.substr(17);
        }
    }
    ClientOptions options;
    environment::EnvironmentReader reader;
    std::atomic_flag calculating = ATOMIC_FLAG_INIT;
};

AcousticClient::AcousticClient(ClientOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}
AcousticClient::~AcousticClient() = default;

CalculateOutcome AcousticClient::Calculate(const TlRequest& request, ProgressCallback progress)
{
    if (m_impl->calculating.test_and_set(std::memory_order_acquire)) {
        return CalculationError{CalculationErrorCode::kBusy, "同一 AcousticClient 已有活动 Calculate"};
    }
    struct ActiveCall
    {
        std::atomic_flag& flag;
        ~ActiveCall() { flag.clear(std::memory_order_release); }
    };
    const ActiveCall guard{m_impl->calculating};
    if (const auto error = ValidateOptions(m_impl->options)) {
        return *error;
    }
    return RunCalculation(request, m_impl->options, m_impl->reader, progress,
                          std::chrono::steady_clock::now() + m_impl->options.timeout);
}
}  // namespace dcp::acoustic
