#include "CalculationSession.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "ResultAssembler.h"
#include "acoustic/Acoustic.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "infra/payload/Payload.h"

namespace dcp::plugin {
namespace {
using namespace execution_contract;
using acoustic::PreparationFailure;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxPlanningSize = 16 * 1024 * 1024;
std::size_t Add(std::size_t left, std::size_t right) noexcept
{
    if (right > std::numeric_limits<std::size_t>::max() - left) {
        return std::numeric_limits<std::size_t>::max();
    }
    return left + right;
}
std::size_t Multiply(std::size_t count, std::size_t width) noexcept
{
    if (count == 0 || width == 0) {
        return 0;
    }
    if (count > std::numeric_limits<std::size_t>::max() / width) {
        return std::numeric_limits<std::size_t>::max();
    }
    return count * width;
}
std::size_t TransferTailSize(std::size_t frameLimit, std::size_t streams) noexcept
{
    // TaskStream发送保留一个Read缓冲和一个packet；stream队列上限为两个1MiB chunk。
    // 小帧队列不超过整帧；每条流再保留元数据/IOBuf块尾部，输入及结果流各计自己的方向。
    const auto chunk = std::min(payload::kChunkBytes, frameLimit);
    const auto queued = std::min(Multiply(payload::kChunkBytes, 2), frameLimit);
    const auto oneStream = Add(Add(Multiply(chunk, 2), queued), acoustic::kMaxCalculationSectionMetadataBytes);
    return Multiply(streams, oneStream);
}
CallFailure Failure(const PreparationFailure& failure)
{
    auto code = ExecutionCode::kExecutionFailed;
    if (failure.code == acoustic::PreparationCode::kInvalidInput) {
        code = ExecutionCode::kInvalidArgument;
    } else if (failure.code == acoustic::PreparationCode::kCapacity) {
        code = ExecutionCode::kUnavailable;
    }
    return {code, failure.message, {}};
}
std::size_t PreparedMemorySize(const acoustic::PreparedSection& section) noexcept
{
    const auto& medium = section.input.medium;
    auto count =
        Add(Add(medium.soundSpeed.range.capacity(), medium.soundSpeed.depth.capacity()),
            medium.soundSpeed.speed.capacity());
    count = Add(count, Add(medium.bathymetry.range.capacity(), medium.bathymetry.waterDepth.capacity()));
    count =
        Add(count,
            Add(medium.bottomRange.capacity(), section.input.solver.verticalArray.actual.elementDepths.capacity()));
    return Add(
        Add(Multiply(count, sizeof(double)),
            Multiply(medium.bottomMaterials.capacity(), sizeof(acoustic::BottomMaterial))),
        acoustic_plugin::PreparationMemorySize(section.preparation)
    );
}
}  // namespace

struct CalculationSession::CaseWork
{
    explicit CaseWork(acoustic_plugin::AcousticCase value)
        : item(std::move(value))
    {
    }
    // unique_ptr保持本对象地址；preparer借用的plan和会话environment从此不移动。
    acoustic_plugin::AcousticCase item;
    std::optional<acoustic_plugin::CalculationPlan> plan;
    std::optional<acoustic_plugin::AcousticEnvironmentPreparer> preparer;
    Clock::time_point deadline;
    std::vector<std::size_t> remoteRoles;
    std::vector<std::optional<acoustic::ExecutionRecord>> receipts;
    std::optional<std::size_t> inputDirection;
    std::vector<std::string> inputs;
    std::size_t window = 1;
    std::size_t leafBudget = 0;
    std::size_t environmentBudget = 0;
    std::size_t completed = 0;
};
CalculationSession::CalculationSession(
    const execution_contract::ExecutionRequest& request, acoustic_plugin::AcousticInput input,
    const acoustic_plugin::AcousticDataCatalog& catalog, PluginRelease target, AcousticWorkflowOptions options
)
    : m_input(std::move(input))
    , m_catalog(catalog)
    , m_target(std::move(target))
    , m_options(options)
    , m_rootSize(request.inputData.capacity() + 1)
{
    m_output.calculationId = request.requestId;
}
CalculationSession::~CalculationSession() = default;
CallFailure CalculationSession::Remember(CallFailure failure)
{
    m_executionMayContinue = m_executionMayContinue || failure.executionMayContinue;
    if (!m_firstFailure) {
        m_firstFailure = failure;
    }
    return failure;
}
ExecutorOutcome CalculationSession::Failed(CallFailure failure) const
{
    failure.executionMayContinue = failure.executionMayContinue || m_executionMayContinue;
    return ExecutorOutcome::Failed(
        failure.code, failure.message, failure.diagnostics, failure.externalCode, failure.executionMayContinue
    );
}
std::optional<CallFailure> CalculationSession::CheckStopped(const CaseWork& work, const WorkflowContext& context) const
{
    if (Clock::now() >= work.deadline) {
        return CallFailure{ExecutionCode::kTimeout, "声学工况期限已过：" + std::to_string(work.item.Index()), {}};
    }
    if (context.StopRequested()) {
        return CallFailure{ExecutionCode::kCancelled, "完整声学计算已请求停止", {}};
    }
    return std::nullopt;
}
std::optional<CallFailure> CalculationSession::VerifyAll() const
{
    for (const auto& work : m_cases) {
        const auto& maybePreparer = work->preparer;
        if (maybePreparer) {
            const auto& preparer = *maybePreparer;
            if (const auto failure = preparer.VerifyData()) {
                return Failure(*failure);
            }
        }
    }
    return std::nullopt;
}
std::size_t CalculationSession::InputMemorySize() const noexcept
{
    // 原接收正文与算法正文覆盖两份；规范化任务、观测和工况数组按仍存活capacity另外计费。
    auto bytes = Add(Multiply(m_rootSize, 2), Add(m_input.TaskJson().capacity(), 1));
    bytes = Add(bytes, Multiply(m_input.Propagation().directions.capacity(), sizeof(double)));
    bytes = Add(bytes, Multiply(m_input.Cases().capacity(), sizeof(acoustic_plugin::AcousticCase)));
    const auto& files = m_input.SourceFiles();
    bytes =
        Add(bytes, Add(Add(Add(files.soundSpeedFilePath.capacity(), 1), Add(files.bathymetryFilePath.capacity(), 1)),
                       Add(files.sedimentFilePath.capacity(), 1)));
    const auto addObservation = [&bytes](const auto& observation) {
        if (observation) {
            bytes =
                Add(bytes, Multiply(Add(observation->speed.capacity(), observation->depth.capacity()), sizeof(double)));
        }
    };
    addObservation(m_input.TaskParameters().observation);
    if (m_environment) {
        addObservation(m_environment->observation);
    }
    bytes = Add(bytes, Add(m_planningSize, Multiply(m_cases.capacity(), sizeof(std::unique_ptr<CaseWork>))));
    for (const auto& work : m_cases) {
        bytes = Add(bytes, sizeof(CaseWork));
        const auto& maybePlan = work->plan;
        if (maybePlan) {
            const auto& plan = *maybePlan;
            bytes = Add(bytes, Multiply(plan.Parameters().bearings.capacity(), sizeof(double)));
            bytes = Add(bytes, Multiply(plan.Sources().capacity(), sizeof(acoustic_plugin::PlannedSource)));
        }
        const auto fields = work->item.FieldMemorySize();
        const auto all = work->item.MemorySize();
        bytes = Add(bytes, all >= fields ? all - fields : std::numeric_limits<std::size_t>::max());
        bytes = Add(bytes, Multiply(work->remoteRoles.capacity(), sizeof(std::size_t)));
        bytes = Add(bytes, Multiply(work->inputs.capacity(), sizeof(std::string)));
        for (const auto& input : work->inputs) {
            bytes = Add(bytes, Add(input.capacity(), 1));
        }
    }
    return bytes;
}
std::size_t CalculationSession::ResultMemorySize() const noexcept
{
    auto bytes = acoustic_plugin::ResultMemorySize(m_output);
    for (const auto& work : m_cases) {
        bytes = Add(bytes, work->item.FieldMemorySize());
        bytes = Add(bytes, Multiply(work->receipts.capacity(), sizeof(std::optional<acoustic::ExecutionRecord>)));
        for (const auto& receipt : work->receipts) {
            if (receipt) {
                const auto& implementation = receipt->implementation;
                bytes =
                    Add(bytes,
                        Add(Add(Add(implementation.pluginId.capacity(), 1), Add(implementation.version.capacity(), 1)),
                            Add(implementation.packageDigest.capacity(), 1)));
                bytes =
                    Add(bytes,
                        Add(Add(receipt->operation.capacity(), 1), Add(receipt->pluginInstanceId.capacity(), 1)));
            }
        }
    }
    return bytes;
}
std::optional<CallFailure> CalculationSession::CheckCapacity(const CaseWork& work, std::size_t transientInput) const
{
    if (Add(InputMemorySize(), transientInput) > m_options.maxInputMemorySize) {
        return CallFailure{ExecutionCode::kUnavailable, "声学规划、角色准备或窗口输入实际capacity超过预算", {}};
    }
    // 已接管矩阵尚存活；当前窗口接收/解码及传输尾部另行保留，不能因移动字节提前释放。
    const auto resultTail =
        Add(Multiply(work.leafBudget, work.window + 2), TransferTailSize(work.leafBudget, work.window));
    if (Add(ResultMemorySize(), resultTail) > m_options.maxResultMemorySize) {
        return CallFailure{ExecutionCode::kUnavailable, "声学角色结果、解码与传输尾部实际capacity超过预算", {}};
    }
    return std::nullopt;
}
std::optional<CallFailure> CalculationSession::InitializeCase(CaseWork& work, const WorkflowContext& context)
{
    if (const auto failure = CheckStopped(work, context)) {
        return failure;
    }
    if (!m_environment) {
        auto resolved = m_catalog.Resolve(m_input.SourceFiles());
        if (const auto* failure = std::get_if<PreparationFailure>(&resolved)) {
            return Failure(*failure);
        }
        m_environment.emplace(std::get<acoustic_plugin::EnvironmentOptions>(std::move(resolved)));
        m_environment->observation = m_input.TaskParameters().observation;
    }
    auto plan = work.item.MakePlan(m_input.Propagation(), m_input.TaskParameters());
    if (const auto* failure = std::get_if<acoustic::InputFailure>(&plan)) {
        return CallFailure{ExecutionCode::kInvalidArgument, failure->message, {}};
    }
    const auto& preparedPlan = work.plan.emplace(std::get<acoustic_plugin::CalculationPlan>(std::move(plan)));
    const auto alreadyOwned = InputMemorySize();
    if (alreadyOwned >= m_options.maxInputMemorySize) {
        return CallFailure{ExecutionCode::kUnavailable, "声学拥有输入超过规划预算", {}};
    }
    auto created = acoustic_plugin::AcousticEnvironmentPreparer::Create(
        m_reader, *m_environment, preparedPlan, std::min(kMaxPlanningSize, m_options.maxInputMemorySize - alreadyOwned)
    );
    if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
        return Failure(*failure);
    }
    auto& preparer = work.preparer.emplace(std::get<acoustic_plugin::AcousticEnvironmentPreparer>(std::move(created)));
    m_planningSize = Add(m_planningSize, preparer.PlanningSize());
    if (const auto failure = CheckStopped(work, context)) {
        return failure;
    }
    auto origin = preparer.InspectOrigin();
    if (const auto* failure = std::get_if<PreparationFailure>(&origin)) {
        return Failure(*failure);
    }
    const auto& sources = preparedPlan.Sources();
    for (std::size_t role = 0; role < sources.size(); ++role) {
        if (work.item.CanPropagate(sources[role].sourceDepth, std::get<acoustic_plugin::AcousticOrigin>(origin))) {
            work.remoteRoles.push_back(role);
        }
    }
    if (!work.remoteRoles.empty()) {
        if (const auto failure = work.item.CheckPropagationMode(m_input.TaskParameters())) {
            return CallFailure{ExecutionCode::kInvalidArgument, failure->message, {}};
        }
    }
    const auto directions = m_input.Propagation().directions.size();
    const auto slots = Multiply(directions, sources.size());
    if (slots == std::numeric_limits<std::size_t>::max()) {
        return CallFailure{ExecutionCode::kUnavailable, "声学工况角色数量超出实际容量", {}};
    }
    auto fieldEstimate = preparer.EstimateResultSize();
    if (work.remoteRoles.size() != sources.size()) {
        const auto columns = std::floor(m_input.Propagation().calRange / m_input.Propagation().rangeResolution) + 1.0;
        if (!std::isfinite(columns) || columns < 1.0 ||
            columns > static_cast<double>(acoustic::kMaxAcousticCells / 70)) {
            return CallFailure{ExecutionCode::kUnavailable, "声学原索引填充网格超过容量", {}};
        }
        const auto count = static_cast<std::size_t>(columns);
        fieldEstimate = std::max(fieldEstimate, Multiply(Add(Multiply(count, 70), Add(count, 70)), sizeof(double)));
    }
    work.leafBudget = Add(fieldEstimate, acoustic::kMaxCalculationSectionMetadataBytes);
    work.environmentBudget = Add(preparer.EstimateEnvironmentSize(), acoustic::kMaxCalculationSectionMetadataBytes);
    if (work.leafBudget > acoustic::kMaxSectionResultBytes) {
        return CallFailure{ExecutionCode::kUnavailable, "声学叶结果预留超过32MiB", {}};
    }
    const auto finalEstimate = Add(ResultMemorySize(), Multiply(work.leafBudget, directions));
    if (finalEstimate > m_finalLimit) {
        return CallFailure{ExecutionCode::kUnavailable, "完整多工况交付结果超过根结果预算", {}};
    }
    // 环境读取/准备/原点扩列/角色复制覆盖四份；每窗口项的body拥有、发送Read、packet和排队尾部四份。
    // 实测编码capacity不超过两份环境预留，故窗口另保留8份环境；移动输入后仍保留通信尾部额度。
    // 结果窗口其余W-1接收与当前3份leaf解码permit分开；permit包含当前接收和返回数组，不重计当前接收。
    const auto currentInput = Add(InputMemorySize(), Multiply(slots, acoustic::kMaxCalculationSectionMetadataBytes));
    const auto baseResult =
        Add(Add(ResultMemorySize(), Multiply(work.leafBudget, slots)),
            Add(Multiply(work.leafBudget, directions), finalEstimate));
    bool fits = false;
    for (std::size_t window = m_options.maxCallWindow; window > 0; --window) {
        const auto inputPeak = Add(currentInput, Multiply(work.environmentBudget, 4 + 8 * window));
        const auto resultPeak =
            Add(baseResult, Add(Multiply(work.leafBudget, window + 2), TransferTailSize(work.leafBudget, window)));
        if (inputPeak <= m_options.maxInputMemorySize && resultPeak <= m_options.maxResultMemorySize) {
            work.window = window;
            fits = true;
            break;
        }
    }
    if (!fits) {
        return CallFailure{ExecutionCode::kUnavailable, "声学多工况规划、双角色窗口或结果峰值超过容量", {}};
    }
    if (const auto failure = work.item.InitializeResults(directions)) {
        return CallFailure{ExecutionCode::kUnavailable, failure->message, {}};
    }
    work.receipts.resize(slots);
    return VerifyAll();
}
std::optional<CallFailure> CalculationSession::PrepareRoles(
    CaseWork& work, std::size_t directionIndex, const WorkflowContext& context
)
{
    auto& maybePreparer = work.preparer;
    const auto& maybePlan = work.plan;
    if (!maybePreparer || !maybePlan) {
        return CallFailure{ExecutionCode::kInternal, "工况尚未完成规划与准备会话建立", {}};
    }
    auto& preparer = *maybePreparer;
    const auto& plan = *maybePlan;
    if (const auto failure = CheckStopped(work, context)) {
        return failure;
    }
    if (const auto failure = VerifyAll()) {
        return failure;
    }
    auto section = preparer.ReadCaseSection(directionIndex);
    if (const auto* failure = std::get_if<PreparationFailure>(&section)) {
        return Failure(*failure);
    }
    auto read = std::get<acoustic_plugin::AcousticEnvironmentPreparer::CaseSection>(std::move(section));
    auto preparation = read.preparation;
    std::vector<double> depths;
    depths.reserve(work.remoteRoles.size());
    for (const auto role : work.remoteRoles) {
        depths.push_back(plan.Sources()[role].sourceDepth);
    }
    std::optional<acoustic::PreparedSection> preparedStorage;
    // 借用emplace返回的完整值；storage固定地址，最后真实角色移动后立即结束该借用。
    acoustic::PreparedSection* base = nullptr;
    if (!depths.empty()) {
        auto prepared = preparer.PrepareCaseSection(std::move(read), depths);
        if (const auto* failure = std::get_if<PreparationFailure>(&prepared)) {
            return Failure(*failure);
        }
        base = &preparedStorage.emplace(std::get<acoustic::PreparedSection>(std::move(prepared)));
        if (PreparedMemorySize(*base) > Multiply(work.environmentBudget, 2)) {
            return CallFailure{ExecutionCode::kUnavailable, "实际准备数组capacity超过冻结的环境预留", {}};
        }
    }
    struct EncodedRole
    {
        acoustic_plugin::ExpectedSection expected;
        std::string bytes;
    };
    std::vector<EncodedRole> encodedRoles;
    encodedRoles.reserve(work.remoteRoles.size());
    std::size_t remaining = depths.size();
    for (const auto& source : plan.Sources()) {
        if (const auto failure = CheckStopped(work, context)) {
            return failure;
        }
        if (const auto failure = VerifyAll()) {
            return failure;
        }
        const auto remote = std::find_if(work.remoteRoles.begin(), work.remoteRoles.end(), [&](std::size_t role) {
            return plan.Sources()[role].sourceRole == source.sourceRole;
        });
        if (remote == work.remoteRoles.end()) {
            const auto& propagation = m_input.Propagation();
            const auto columns =
                static_cast<std::size_t>(std::floor(propagation.calRange / propagation.rangeResolution) + 1.0);
            auto constant = acoustic::MakeConstantField(
                {0.0, propagation.rangeResolution * 1000.0, columns, propagation.depthResolution,
                 m_input.TaskParameters().solver}
            );
            if (const auto* failure = std::get_if<acoustic::InputFailure>(&constant)) {
                return CallFailure{ExecutionCode::kInvalidArgument, failure->message, {}};
            }
            auto local = acoustic_plugin::CollectLocalSource(
                source.sourceRole, {work.item.Frequency(), source.sourceDepth, std::nullopt},
                std::get<acoustic::SectionField>(std::move(constant)), preparation
            );
            if (const auto failure = work.item.AcceptLocal(directionIndex, std::move(local))) {
                return CallFailure{ExecutionCode::kExecutionFailed, failure->message, {}};
            }
            continue;
        }
        if (!base) {
            return CallFailure{ExecutionCode::kInternal, "真实传播角色没有完整的环境准备值", {}};
        }
        auto& baseSection = *base;
        acoustic::PreparedSection owned;
        if (remaining == 1) {
            owned = std::move(baseSection);
            preparedStorage.reset();
            base = nullptr;
        } else {
            owned = baseSection;
        }
        --remaining;
        auto installed =
            acoustic::PrepareSource(std::move(owned), source.sourceDepth, plan.Parameters().solver.verticalArray);
        if (const auto* failure = std::get_if<PreparationFailure>(&installed)) {
            return Failure(*failure);
        }
        auto prepared = std::get<acoustic::PreparedSection>(std::move(installed));
        auto effective = prepared.input.solver;
        prepared.effective.ApplyTo(effective);
        acoustic::SectionKey key{work.item.Index(), directionIndex, source.sourceRole};
        acoustic_plugin::ExpectedSection expected{
            key,
            {acoustic_plugin::MakeSource(prepared.input), prepared.input.grid, effective.settings, prepared.preparation}
        };
        auto encoded =
            acoustic::SectionCodec::EncodeTask({key, std::move(prepared.input), std::move(prepared.preparation)});
        if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&encoded)) {
            return CallFailure{ExecutionCode::kUnavailable, failure->message, {}};
        }
        auto bytes = std::get<std::string>(std::move(encoded));
        if (bytes.capacity() > Multiply(work.environmentBudget, 2)) {
            return CallFailure{ExecutionCode::kUnavailable, "实际叶编码capacity超过环境与角色输入预留", {}};
        }
        encodedRoles.push_back({std::move(expected), std::move(bytes)});
    }
    // 所有角色均完成准备和编码后才固定远端槽、开放第一份输入；local场不生成远端合同。
    work.inputs.clear();
    work.inputs.reserve(encodedRoles.size());
    for (auto& role : encodedRoles) {
        if (const auto failure = work.item.ExpectResult(std::move(role.expected))) {
            return CallFailure{ExecutionCode::kExecutionFailed, failure->message, {}};
        }
        work.inputs.push_back(std::move(role.bytes));
    }
    work.inputDirection = directionIndex;
    if (const auto failure = CheckCapacity(work)) {
        return failure;
    }
    return VerifyAll();
}
CallResult<PreparedChildCall> CalculationSession::PrepareInput(
    CaseWork& work, std::size_t index, const WorkflowContext& context
)
{
    try {
        const auto& maybePlan = work.plan;
        if (!maybePlan || work.remoteRoles.empty()) {
            return Remember({ExecutionCode::kInternal, "惰性派发缺少已规划的真实角色", {}});
        }
        const auto& plan = *maybePlan;
        if (const auto failure = CheckStopped(work, context)) {
            return Remember(*failure);
        }
        const auto direction = index / work.remoteRoles.size();
        const auto role = index % work.remoteRoles.size();
        if (role == 0) {
            if (const auto failure = PrepareRoles(work, direction, context)) {
                return Remember(*failure);
            }
        }
        if (!work.inputDirection || *work.inputDirection != direction || role >= work.inputs.size()) {
            return Remember({ExecutionCode::kInternal, "工况方向与预备角色输入不一致", {}});
        }
        if (const auto failure = VerifyAll()) {
            return Remember(*failure);
        }
        if (const auto failure = CheckStopped(work, context)) {
            return Remember(*failure);
        }
        context.ReportProgress({"Calculating", work.completed, Multiply(plan.SectionCount(), work.remoteRoles.size())});
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(work.deadline - Clock::now()).count();
        if (remaining <= 0) {
            return Remember({ExecutionCode::kTimeout, "声学工况剩余期限不足一毫秒", {}});
        }
        PreparedChildCall prepared{std::move(work.inputs[role]), static_cast<std::uint64_t>(remaining)};
        if (role + 1 == work.inputs.size()) {
            work.inputs.clear();
            work.inputDirection.reset();
        }
        return prepared;
    } catch (const std::bad_alloc&) {
        return Remember({ExecutionCode::kUnavailable, "声学角色准备或编码内存分配失败", {}});
    }
}
std::optional<CallFailure> CalculationSession::Consume(
    CaseWork& work, std::size_t index, ExecutionOutcome&& result, const WorkflowContext& context
)
{
    try {
        if (!result.IsSucceeded()) {
            const auto& failure = std::get<ExecutionFailure>(result.value);
            return Remember(
                {failure.code, result.message, failure.diagnostics, failure.externalCode, result.ExecutionMayContinue()}
            );
        }
        if (const auto failure = CheckStopped(work, context)) {
            return Remember(*failure);
        }
        auto success = std::get<ExecutionSuccess>(std::move(result.value));
        const auto& actual = success.receipt;
        if (actual.target != m_target || actual.operation != acoustic_plugin::kSolveSectionOperation ||
            actual.pluginInstanceId.empty()) {
            return Remember({ExecutionCode::kInstanceMismatch, "声学子结果实际发布、操作或实例回执不匹配", {}});
        }
        if (success.resultEncoding != PayloadEncoding::kProtobuf) {
            return Remember({ExecutionCode::kExecutionFailed, "声学子结果编码不匹配", {}});
        }
        if (const auto failure = VerifyAll()) {
            return Remember(*failure);
        }
        const auto& maybePlan = work.plan;
        if (!maybePlan || work.remoteRoles.empty()) {
            return Remember({ExecutionCode::kInternal, "叶消费缺少已规划的真实角色", {}});
        }
        const auto& plan = *maybePlan;
        const auto direction = index / work.remoteRoles.size();
        const auto role = work.remoteRoles[index % work.remoteRoles.size()];
        const auto key = acoustic::SectionKey{work.item.Index(), direction, plan.Sources()[role].sourceRole};
        if (success.resultData.size() > work.leafBudget) {
            return Remember({ExecutionCode::kUnavailable, "声学子结果实际字节超过冻结叶预算", {}});
        }
        const auto occupied =
            Add(ResultMemorySize(),
                Add(Multiply(work.leafBudget, work.window - 1), TransferTailSize(work.leafBudget, work.window)));
        if (occupied >= m_options.maxResultMemorySize) {
            return Remember({ExecutionCode::kUnavailable, "声学结果解码工作许可已耗尽", {}});
        }
        const auto permit = std::min(Multiply(work.leafBudget, 3), m_options.maxResultMemorySize - occupied);
        const auto receivedCapacity = Add(success.resultData.capacity(), 1);
        if (receivedCapacity >= permit) {
            return Remember({ExecutionCode::kUnavailable, "声学接收缓冲capacity超过解码工作许可", {}});
        }
        const acoustic::DecodeOptions decodeOptions{work.leafBudget, permit, receivedCapacity};
        auto decoded = acoustic::SectionCodec::DecodeResult(success.resultData, decodeOptions);
        if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
            return Remember(
                {failure->code == acoustic::CodecFailureCode::kCapacity ? ExecutionCode::kUnavailable
                                                                        : ExecutionCode::kExecutionFailed,
                 failure->message,
                 {}}
            );
        }
        auto value = std::get<acoustic::SectionResult>(std::move(decoded));
        if (value.key != key) {
            return Remember({ExecutionCode::kExecutionFailed, "实际叶结果与Call工况、方向、角色索引不一致", {}});
        }
        if (const auto failure = work.item.AcceptResult(std::move(value))) {
            return Remember({ExecutionCode::kExecutionFailed, failure->message, {}});
        }
        work.receipts[direction * plan.Sources().size() + role] = acoustic::ExecutionRecord{
            key,
            {actual.target.pluginId, actual.target.version, actual.target.packageDigest},
            actual.operation,
            actual.pluginInstanceId
        };
        ++work.completed;
        if (const auto failure = CheckCapacity(work)) {
            return Remember(*failure);
        }
        if (const auto failure = VerifyAll()) {
            return Remember(*failure);
        }
        if (const auto failure = CheckStopped(work, context)) {
            return Remember(*failure);
        }
        context.ReportProgress({"Calculating", work.completed, Multiply(plan.SectionCount(), work.remoteRoles.size())});
        return std::nullopt;
    } catch (const std::bad_alloc&) {
        return Remember({ExecutionCode::kUnavailable, "声学叶结果解码或接管内存分配失败", {}});
    }
}
ExecutorOutcome CalculationSession::Run(const WorkflowContext& context)
{
    if (!context.RootTaskId().empty()) {
        m_output.calculationId = context.RootTaskId();
    }
    m_finalLimit = std::min(context.MaxResultSize(), acoustic::kMaxCalculationResultBytes);
    if (InputMemorySize() > m_options.maxInputMemorySize) {
        return Failed({ExecutionCode::kUnavailable, "声学根拥有正文与规范化输入超过容量", {}});
    }
    m_cases.reserve(m_input.Cases().size());
    m_output.cases.reserve(m_input.Cases().size());
    for (const auto& item : m_input.Cases()) {
        auto owned = std::make_unique<CaseWork>(item);

        auto& work = *owned;
        m_cases.push_back(std::move(owned));
        context.ReportProgress({"Preparing", m_output.cases.size(), m_input.Cases().size()});
        // Preparing通知不执行业务准备；期限从其后的首次工况准备计时。
        work.deadline = Clock::now() + std::chrono::milliseconds(m_options.caseTimeout);
        if (const auto failure = CheckStopped(work, context)) {
            return Failed(*failure);
        }
        if (item.IsCalculated(m_input.Propagation().acType)) {
            if (const auto failure = InitializeCase(work, context)) {
                return Failed(*failure);
            }
            if (work.remoteRoles.empty()) {
                for (std::size_t direction = 0; direction < m_input.Propagation().directions.size(); ++direction) {
                    if (const auto failure = PrepareRoles(work, direction, context)) {
                        return Failed(*failure);
                    }
                }
            } else {
                const auto& maybePlan = work.plan;
                if (!maybePlan) {
                    return Failed({ExecutionCode::kInternal, "工况建立后缺少稳定计划", {}});
                }
                const auto& plan = *maybePlan;
                PluginCaller::PreparedInputPreparer prepare = [&](std::size_t index) {
                    return PrepareInput(work, index, context);
                };
                const auto summary = context.ForPlugin(m_target.pluginId)
                                         .Call(
                                             acoustic_plugin::kSolveSectionOperation,
                                             Multiply(plan.SectionCount(), work.remoteRoles.size()), std::move(prepare),
                                             [&](std::size_t index, ExecutionOutcome&& result) {
                                                 return Consume(work, index, std::move(result), context);
                                             },
                                             {work.window, CallFailurePolicy::kStopPending, work.leafBudget}
                                         );
                for (const auto& outcome : summary.items) {
                    if (const auto* failure = std::get_if<CallFailure>(&outcome)) {
                        m_executionMayContinue = m_executionMayContinue || failure->executionMayContinue;
                        if (!m_firstFailure) {
                            m_firstFailure = *failure;
                        }
                    }
                }
                if (m_firstFailure) {
                    return Failed(*m_firstFailure);
                }
                if (std::any_of(summary.items.begin(), summary.items.end(), [](const auto& outcome) {
                        return std::holds_alternative<CallNotDispatched>(outcome);
                    })) {
                    return Failed({ExecutionCode::kExecutionFailed, "声学工况缺少必需叶派发", {}});
                }
            }
        }
        if (const auto failure = CheckStopped(work, context)) {
            return Failed(*failure);
        }
        if (const auto failure = VerifyAll()) {
            return Failed(*failure);
        }
        context.ReportProgress({"Assembling", m_output.cases.size(), m_input.Cases().size()});
        auto assembled = work.item.Assemble(m_input.Propagation());
        if (const auto* failure = std::get_if<acoustic::ResultFailure>(&assembled)) {
            return Failed({ExecutionCode::kExecutionFailed, failure->message, {}});
        }
        if (const auto failure = CheckStopped(work, context)) {
            return Failed(*failure);
        }
        if (const auto failure = VerifyAll()) {
            return Failed(*failure);
        }
        m_output.cases.push_back(std::get<acoustic::CaseResult>(std::move(assembled)));
        for (auto& receipt : work.receipts) {
            if (receipt) {
                m_output.executions.push_back(std::move(*receipt));
                receipt.reset();
            }
        }
        if (const auto failure = CheckCapacity(work)) {
            return Failed(*failure);
        }
    }
    if (const auto failure = VerifyAll()) {
        return Failed(*failure);
    }
    context.ReportProgress({"Encoding", m_output.cases.size(), m_input.Cases().size()});
    if (context.StopRequested()) {
        return Failed({ExecutionCode::kCancelled, "完整声学最终编码已请求停止", {}});
    }
    // 前面的case完成其合成后不再按旧期限过期；最后case承担完整根编码/交付复核。
    // 单case因此同样检查最终编码前后，父停止和所有冻结文件身份始终参与判断。
    if (const auto failure = CheckStopped(*m_cases.back(), context)) {
        return Failed(*failure);
    }
    const auto ownedResult = ResultMemorySize();
    if (Add(ownedResult, Add(ownedResult, TransferTailSize(ownedResult, 1))) > m_options.maxResultMemorySize) {
        return Failed({ExecutionCode::kUnavailable, "完整多工况结果与最终编码峰值超过容量", {}});
    }
    // 最终编码也只能借用剩余结果permit；TaskStream尾部由帧上界推导，不能先分配再拒绝。
    const auto remaining = m_options.maxResultMemorySize - ownedResult;
    const auto transferTail = TransferTailSize(std::min(m_finalLimit, remaining), 1);
    if (transferTail >= remaining || remaining - transferTail <= 1) {
        return Failed({ExecutionCode::kUnavailable, "完整结果剩余额度不能容纳编码与传输尾部", {}});
    }
    const auto publicationMaximum = std::min(m_finalLimit, remaining - transferTail - 1);
    auto encoded = acoustic::EncodeCalculationResult(m_output, publicationMaximum);
    if (const auto* failure = std::get_if<acoustic::CalculationCodecFailure>(&encoded)) {
        return Failed(
            {failure->code == acoustic::CodecFailureCode::kCapacity ? ExecutionCode::kUnavailable
                                                                    : ExecutionCode::kExecutionFailed,
             failure->message,
             {}}
        );
    }
    auto bytes = std::get<std::string>(std::move(encoded));
    if (Add(ownedResult, Add(Add(bytes.capacity(), 1), TransferTailSize(bytes.size(), 1))) >
        m_options.maxResultMemorySize) {
        return Failed({ExecutionCode::kUnavailable, "实际最终编码capacity超过根结果峰值预算", {}});
    }
    if (const auto failure = VerifyAll()) {
        return Failed(*failure);
    }
    if (context.StopRequested()) {
        return Failed({ExecutionCode::kCancelled, "完整声学交付前已请求停止", {}});
    }
    if (const auto failure = CheckStopped(*m_cases.back(), context)) {
        return Failed(*failure);
    }
    // 根成功仅交付完整拥有正文；原子存储、结果确认及真实退出仍由Platform/框架维护。
    return ExecutorOutcome::Succeeded(std::move(bytes));
}
}  // namespace dcp::plugin
