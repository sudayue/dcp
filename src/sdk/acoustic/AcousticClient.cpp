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
#include "Protocol/Acoustic/SectionCodec.h"
#include "ResultAssembler.h"
#include "SessionBudget.h"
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
                             std::all_of(options.version->begin(), options.version->end(), [](unsigned char value) {
                                 return value > 32 && value < 127;
                             }));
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

struct ActiveJob
{
    std::size_t jobIndex;
    std::size_t taskIndex;
    ExpectedSection expected;
    std::size_t resultBudget;
};

/** @brief 一次阻塞计算的状态与完成权；借用对象覆盖 Run，不创建后台线程。 */
class CalculationSession
{
public:
    CalculationSession(
        CalculationPlan plan, const EnvironmentOptions& environment, const ClientOptions& options,
        environment::EnvironmentReader& reader, const ProgressCallback& callback, CalculationDeadline deadline
    )
        : m_environment(environment)
        , m_options(options)
        , m_reader(reader)
        , m_callback(callback)
        , m_deadline(deadline)
        , m_progress{CalculationStage::kPreparing, 0, 0, 0}
        , m_plan(std::move(plan))
        , m_preparedSection(m_plan.SectionCount())
    {
    }
    CalculateOutcome Run()
    {
        m_progress.totalTasks = m_plan.TaskCount();
        if (const auto error = Initialize()) {
            return *error;
        }
        while ((!m_failure && m_next < m_plan.TaskCount()) || !m_active.empty()) {
            if (std::chrono::steady_clock::now() >= m_deadline) {
                NoteFailure({CalculationErrorCode::kTimeout, "计算总期限已到达，服务端在途算法可能继续执行"});
                break;
            }
            FillWindow();
            CollectResults();
        }
        return Finish();
    }

private:
    void NoteFailure(CalculationError error, std::optional<std::size_t> task = std::nullopt)
    {
        if (!m_failure) {
            error.failedTaskIndex = task;
            m_failure = std::move(error);
        }
    }
    void ReportProgress()
    {
        if (!m_callback || m_failure) {
            return;
        }
        try {
            m_callback(m_progress);
        } catch (const std::exception& error) {
            NoteFailure(
                {CalculationErrorCode::kCallbackFailed,
                 std::string("进度回调失败：") + std::string(std::string_view(error.what()).substr(0, 4096))}
            );
        } catch (...) {
            NoteFailure({CalculationErrorCode::kCallbackFailed, "进度回调抛出未知异常"});
        }
    }
    std::optional<CalculationError> Initialize()
    {
        ReportProgress();
        if (m_failure) {
            return *m_failure;
        }
        auto created = AcousticEnvironmentPreparer::Create(m_reader, m_environment, m_plan);
        if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
            return PreparationError(*failure);
        }
        m_preparer.emplace(std::get<AcousticEnvironmentPreparer>(std::move(created)));
        auto estimate = m_preparer->EstimateResultBytes();
        if (const auto* failure = std::get_if<PreparationFailure>(&estimate)) {
            return PreparationError(*failure);
        }
        if (const auto error =
                CheckResultBudget(std::get<std::size_t>(estimate), m_plan.TaskCount(), m_options.maxResultBytes)) {
            return *error;
        }
        m_transport.emplace(m_options);
        auto discovered = m_transport->Discover(m_deadline);
        if (const auto* error = std::get_if<CalculationError>(&discovered)) {
            return *error;
        }
        m_implementation = std::get<ImplementationInfo>(std::move(discovered));
        m_calculationId = dcp::GenerateUuidV4();
        m_jobs.reserve(m_plan.TaskCount());
        m_active.reserve(m_options.maxInFlight);
        m_results.resize(m_plan.TaskCount());
        m_progress.stage = CalculationStage::kCalculating;
        return std::nullopt;
    }
    bool PrepareSection(std::size_t sectionIndex)
    {
        // 仅由成功 Initialize 后的 FillWindow 调用；准备对象保留到本会话析构。
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        auto& preparer = *m_preparer;
        auto outcome = preparer.Prepare(m_plan.Parameters().bearingsDeg[sectionIndex]);
        if (const auto* error = std::get_if<PreparationFailure>(&outcome)) {
            NoteFailure(PreparationError(*error), m_next);
            return false;
        }
        m_prepared = std::get<PreparedSection>(std::move(outcome));
        m_preparedSection = sectionIndex;
        if ((m_prepared->EnvironmentBytes() + kResultMetadataBytes) >
            m_options.maxBufferedInputBytes / kInputBufferCopies) {
            NoteFailure({CalculationErrorCode::kCapacity, "准备、编码和 HTTP 暂存的输入内存预留超过预算"}, m_next);
            return false;
        }

        return true;
    }
    struct Submission
    {
        std::string payload;
        ExpectedSection expected;
        std::size_t resultBudget;
    };
    std::variant<Submission, CalculationError> PrepareSubmission(
        std::size_t sectionIndex, const PlannedSource& source, PreparedSection& prepared
    )
    {
        auto& input = prepared.input;
        input.sourceDepthM = source.sourceDepthM;
        const SectionIdentity identity{
            m_calculationId, m_calculationId + "-" + std::to_string(m_next), sectionIndex, source.sourceRole,
            m_plan.Parameters().bearingsDeg[sectionIndex]
        };
        auto encoded = SectionCodec::EncodeTask(identity, prepared.preparation, input);
        if (const auto* failure = std::get_if<SectionCodecFailure>(&encoded)) {
            return CalculationError{CalculationErrorCode::kInvalidArgument, failure->message};
        }
        auto payload = std::get<std::string>(std::move(encoded));
        if (payload.size() > m_options.maxInputBytes) {
            return CalculationError{CalculationErrorCode::kCapacity, "单断面编码输入超过 SDK 预算"};
        }
        const auto resultBytes = InputContract::ResultBytes(input.grid);
        if (!resultBytes) {
            return CalculationError{CalculationErrorCode::kCapacity, "实际结果网格超出支持容量"};
        }
        auto effective = input.solver;
        prepared.effective.ApplyTo(effective);
        ExpectedSection expected{
            identity, {input.frequencyHz, input.sourceDepthM, input.grid, std::move(effective), prepared.preparation}
        };
        return Submission{std::move(payload), std::move(expected), *resultBytes + kResultMetadataBytes};
    }
    void FillWindow()
    {
        // Run 仅在 Initialize 成功后调用；通信对象在本会话结束前不会重置。
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        auto& transport = *m_transport;
        while (!m_failure && m_next < m_plan.TaskCount() && m_active.size() < m_options.maxInFlight) {
            const auto sectionIndex = m_next / m_plan.Sources().size();
            const auto& source = m_plan.Sources()[m_next % m_plan.Sources().size()];
            if ((!m_prepared || m_preparedSection != sectionIndex) && !PrepareSection(sectionIndex)) {
                break;
            }

            // PrepareSection 成功发布准备结果；编码同步借用同一份物理环境。
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            auto prepared = PrepareSubmission(sectionIndex, source, *m_prepared);
            if (const auto* error = std::get_if<CalculationError>(&prepared)) {
                NoteFailure(*error, m_next);
                break;
            }
            auto submission = std::get<Submission>(std::move(prepared));
            auto submitted = transport.Submit(
                m_implementation, submission.expected.identity.taskId, std::move(submission.payload),
                submission.resultBudget, m_deadline
            );
            const auto jobIndex = m_jobs.size();
            m_jobs.push_back(std::move(submitted.job));
            if (!m_jobs.back().jobId.empty()) {
                m_active.push_back({jobIndex, m_next, std::move(submission.expected), submission.resultBudget});
            }
            if (submitted.failure) {
                NoteFailure(std::move(*submitted.failure), m_next);
            }
            ++m_next;
            if (m_next >= m_plan.TaskCount() || m_next / m_plan.Sources().size() != m_preparedSection) {
                m_prepared.reset();
            }
            ReportProgress();
        }
    }
    void CollectResults()
    {
        // Run 仅在 Initialize 成功后调用；失败收敛也借用同一通信对象。
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        auto& transport = *m_transport;
        if (m_failure) {
            m_prepared.reset();
        }
        bool finishedAny = false;
        for (std::size_t index = 0; index < m_active.size();) {
            auto& pending = m_active[index];
            auto& job = m_jobs[pending.jobIndex];
            auto queried = transport.Poll(job, m_implementation, m_deadline);
            bool finished = false;
            if (const auto* error = std::get_if<CalculationError>(&queried)) {
                NoteFailure(*error, pending.taskIndex);
                if (job.state != RemoteJobState::kSucceeded) {
                    job.state = RemoteJobState::kUnknown;
                    job.executionMayContinue = true;
                }
                finished = true;
            } else {
                const auto& snapshot = std::get<JobSnapshot>(queried);
                job.state = snapshot.state;
                job.executionMayContinue = snapshot.failure && snapshot.failure->executionMayContinue;
                if (snapshot.failure) {
                    NoteFailure(*snapshot.failure, pending.taskIndex);
                    finished = true;
                } else if (snapshot.state == RemoteJobState::kSucceeded) {
                    finished = true;
                    CollectResult(pending, job, snapshot);
                }
            }
            if (finished) {
                m_active.erase(m_active.begin() + static_cast<std::ptrdiff_t>(index));
                finishedAny = true;
                ReportProgress();
            } else {
                ++index;
            }
        }
        if (!finishedAny && !m_active.empty()) {
            std::this_thread::sleep_until(
                std::min(m_deadline, std::chrono::steady_clock::now() + m_options.pollInterval)
            );
        }
    }
    void CollectResult(const ActiveJob& pending, RemoteJobInfo& job, const JobSnapshot& snapshot)
    {
        if (!m_failure && snapshot.resultBytes > pending.resultBudget) {
            NoteFailure({CalculationErrorCode::kCapacity, "断面成功结果超过预留的下载解码预算"}, pending.taskIndex);
        }
        if (!m_failure) {
            // 只由成功初始化后的 CollectResults 调用，通信对象覆盖完整下载过程。
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            auto& transport = *m_transport;
            auto downloaded = transport.Download(job, m_implementation, snapshot, m_deadline);
            if (const auto* error = std::get_if<CalculationError>(&downloaded)) {
                NoteFailure(*error, pending.taskIndex);
            } else {
                auto decoded = SectionCodec::DecodeResult(std::get<std::string>(downloaded));
                if (const auto* error = std::get_if<SectionCodecFailure>(&decoded)) {
                    NoteFailure({CalculationErrorCode::kProtocol, error->message}, pending.taskIndex);
                } else {
                    auto result = std::get<SectionResultMessage>(std::move(decoded));
                    if (const auto error =
                            AcceptSectionResult(std::move(result), pending.expected, m_results[pending.taskIndex])) {
                        NoteFailure(*error, pending.taskIndex);
                    } else {
                        const auto sectionBegin = pending.expected.identity.sectionIndex * m_plan.Sources().size();
                        bool complete = true;
                        for (std::size_t role = 0; role < m_plan.Sources().size(); ++role) {
                            complete = complete && m_results[sectionBegin + role].has_value();
                        }
                        if (complete) {
                            ++m_progress.completedSections;
                        }
                        ++m_progress.completedTasks;
                    }
                }
            }
        }
    }
    CalculateOutcome Finish()
    {
        for (const auto& pending : m_active) {
            auto& job = m_jobs[pending.jobIndex];
            job.executionMayContinue = true;
        }
        if (!m_failure && std::chrono::steady_clock::now() >= m_deadline) {
            NoteFailure({CalculationErrorCode::kTimeout, "计算完成后总期限已到达"});
        }
        if (!m_failure) {
            auto assembled = AssembleResults(m_calculationId, m_implementation, std::move(m_results), m_plan);
            if (const auto* error = std::get_if<CalculationError>(&assembled)) {
                NoteFailure(*error);
            } else {
                m_progress.stage = CalculationStage::kCompleted;
                m_progress.completedSections = m_plan.SectionCount();
                ReportProgress();
                if (!m_failure && std::chrono::steady_clock::now() >= m_deadline) {
                    NoteFailure({CalculationErrorCode::kTimeout, "完成回调后总期限已到达"});
                }
                if (!m_failure) {
                    return std::get<TlResult>(std::move(assembled));
                }
            }
        }
        if (!m_failure) {
            return CalculationError{CalculationErrorCode::kProtocol, "SDK 未得到完整结果或明确失败"};
        }
        auto error = std::move(*m_failure);
        error.completedTasks = m_progress.completedTasks;
        error.executionMayContinue =
            std::any_of(m_jobs.begin(), m_jobs.end(), [](const auto& job) { return job.executionMayContinue; });
        error.jobs = std::move(m_jobs);
        return error;
    }

    const EnvironmentOptions& m_environment;
    const ClientOptions& m_options;
    environment::EnvironmentReader& m_reader;
    const ProgressCallback& m_callback;
    const CalculationDeadline m_deadline;
    std::optional<CalculationError> m_failure;
    Progress m_progress;
    const CalculationPlan m_plan;
    std::optional<DcpJobClient> m_transport;
    ImplementationInfo m_implementation;
    std::string m_calculationId;
    std::optional<AcousticEnvironmentPreparer> m_preparer;
    std::optional<PreparedSection> m_prepared;
    std::size_t m_preparedSection;
    std::vector<RemoteJobInfo> m_jobs;
    std::vector<ActiveJob> m_active;
    std::vector<std::optional<SectionResultMessage>> m_results;
    std::size_t m_next = 0;
};
}  // namespace

struct AcousticClient::Impl
{
    explicit Impl(ClientOptions input)
        : options(std::move(input))
        , reader(environment::EnvironmentReaderOptions{
              8, 8 * 1024 * 1024, 65536,
              std::min<std::size_t>(
                  2 * 1024 * 1024, options.maxBufferedInputBytes / sizeof(double) / kInputBufferCopies
              )
          })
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
    const auto deadline = std::chrono::steady_clock::now() + m_impl->options.timeout;
    auto planned = PlanCalculation(request.calculation);
    if (const auto* failure = std::get_if<InputFailure>(&planned)) {
        return CalculationError{CalculationErrorCode::kInvalidArgument, failure->message};
    }
    return CalculationSession(
               std::get<CalculationPlan>(std::move(planned)), request.environment, m_impl->options, m_impl->reader,
               progress, deadline
    )
        .Run();
}
}  // namespace dcp::acoustic
