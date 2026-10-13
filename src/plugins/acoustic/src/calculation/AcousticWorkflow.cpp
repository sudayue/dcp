
#include "AcousticWorkflow.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "AcousticEnvironmentPreparer.h"
#include "ResultAssembler.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "request/CalculationJson.h"

namespace dcp::plugin {
namespace {
using namespace execution_contract;
using acoustic::PreparationFailure;
constexpr std::size_t kTransferBufferBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxPlanningSize = 16 * 1024 * 1024;

std::optional<CallFailure> CheckStopped(const WorkflowContext& context)
{
    if (context.StopRequested()) {
        return CallFailure{ExecutionCode::kCancelled, "完整声学计算已请求停止", {}};
    }
    return std::nullopt;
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
ExecutorOutcome Failed(const CallFailure& failure)
{
    return ExecutorOutcome::Failed(
        failure.code, failure.message, failure.diagnostics, failure.externalCode, failure.executionMayContinue
    );
}
std::size_t PreparedMemory(const acoustic::PreparedSection& prepared)
{
    const auto& medium = prepared.input.medium;
    return sizeof(double) * (medium.soundSpeed.speed.capacity() + medium.soundSpeed.range.capacity() +
                             medium.soundSpeed.depth.capacity() + medium.bathymetry.range.capacity() +
                             medium.bathymetry.waterDepth.capacity() + medium.bottomRange.capacity()) +
           sizeof(acoustic::BottomMaterial) * medium.bottomMaterials.capacity() +
           acoustic::kMaxCalculationSectionMetadataBytes;
}
/** 一次有效计算的拥有状态。Call的用户闭包只在父activity中借用此对象，RPC回调不保存它。 */
class CalculationSession final
{
public:
    CalculationSession(
        std::string id, acoustic_plugin::CalculationPlan plan, acoustic_plugin::EnvironmentOptions environment,
        PluginRelease target, AcousticWorkflowOptions options, std::size_t rootBytes
    )
        : m_id(std::move(id))
        , m_plan(std::move(plan))
        , m_environment(std::move(environment))
        , m_target(std::move(target))
        , m_options(options)
        , m_rootSize(rootBytes)
    {
    }
    ExecutorOutcome Run(const WorkflowContext& context)
    {
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        context.ReportProgress({"Preparing", 0, m_plan.TaskCount()});
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        if (const auto failure = Initialize(context.MaxResultSize())) {
            return Failed(*failure);
        }
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        const auto summary = context.ForPlugin(std::string(m_target.pluginId))
                                 .Call(
                                     acoustic_plugin::kSolveSectionOperation, m_plan.TaskCount(),
                                     [&](std::size_t taskIndex) { return PrepareInput(taskIndex, context); },
                                     [&](std::size_t index, ExecutionOutcome&& result) {
                                         return Consume(index, std::move(result), context);
                                     },
                                     {m_options.maxCallWindow, CallFailurePolicy::kStopPending}, m_leafBudget
                                 );
        for (const auto& item : summary.items) {
            if (const auto* failure = std::get_if<CallFailure>(&item)) {
                return Failed(*failure);
            }
            if (std::holds_alternative<CallNotDispatched>(item)) {
                return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "声学集合未完成全部必需派发");
            }
        }
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        if (const auto failure = Verify()) {
            return Failed(*failure);
        }
        context.ReportProgress({"Assembling", m_plan.TaskCount(), m_plan.TaskCount()});
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        auto assembled = acoustic_plugin::AssembleResults(
            m_id, {m_target.pluginId, m_target.version, m_target.packageDigest}, std::move(m_results), m_plan
        );
        if (const auto* failure = std::get_if<acoustic::ResultFailure>(&assembled)) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
        }
        auto result = std::get<acoustic::CompletedResult>(std::move(assembled));
        result.executions = std::move(m_receipts);
        context.ReportProgress({"Encoding", m_plan.TaskCount(), m_plan.TaskCount()});
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        const auto maximum = std::min(context.MaxResultSize(), acoustic::kMaxCalculationResultBytes);
        auto encoded = acoustic::EncodeCalculationResult(result, maximum);
        if (const auto* failure = std::get_if<acoustic::CalculationCodecFailure>(&encoded)) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, failure->message);
        }
        if (const auto failure = Verify()) {
            return Failed(*failure);
        }
        if (const auto failure = CheckStopped(context)) {
            return Failed(*failure);
        }
        // Complete由平台最终存储原子发布产生；这里仅交付拥有结果。
        return ExecutorOutcome::Succeeded(std::get<std::string>(std::move(encoded)));
    }

private:
    std::optional<CallFailure> Initialize(std::size_t finalLimit)
    {
        if (m_rootSize > m_options.maxInputMemorySize / 2) {
            return CallFailure{ExecutionCode::kUnavailable, "声学根输入超过准备预算", {}};
        }
        const auto availableInputSize = m_options.maxInputMemorySize - 2 * m_rootSize;
        auto created = acoustic_plugin::AcousticEnvironmentPreparer::Create(
            m_reader, m_environment, m_plan, std::min(kMaxPlanningSize, availableInputSize)
        );
        if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
            return Failure(*failure);
        }
        m_preparer.emplace(std::get<acoustic_plugin::AcousticEnvironmentPreparer>(std::move(created)));
        auto& preparer = m_preparer.value();
        m_leafBudget = preparer.EstimateResultSize() + acoustic::kMaxCalculationSectionMetadataBytes;
        if (m_leafBudget > acoustic::kMaxSectionResultBytes) {
            return CallFailure{ExecutionCode::kUnavailable, "声学断面结果预留超过32MiB", {}};
        }
        // 准备/原点扩列/protobuf编码峰值四份；protobuf材料字段最多按两倍环境数组预留，
        // 窗口每项覆盖编码输入与实际传输副本。实际capacity及编码长度在派发前复核。
        const auto inputCopies = 4 + 4 * m_options.maxCallWindow;
        const auto environmentBudget =
            preparer.EstimateEnvironmentSize() + acoustic::kMaxCalculationSectionMetadataBytes;
        // 冻结会话保活全方向小采样和元数据，固定计费一次；单方向大数组仍按原角色/窗口峰值计费。
        const auto planningSize = preparer.PlanningSize();
        if (planningSize > availableInputSize ||
            environmentBudget > (availableInputSize - planningSize) / inputCopies) {
            return CallFailure{ExecutionCode::kUnavailable, "声学准备、角色编码与传输输入峰值超过预算", {}};
        }
        m_environmentBudget = environmentBudget;
        // 原角色结果、最终编码、窗口结果与解码三份尾部，另保留四路分块传输缓冲。
        const auto resultCopies = m_plan.TaskCount() + m_plan.SectionCount() + m_options.maxCallWindow + 3;
        if (m_options.maxResultMemorySize <= kTransferBufferBytes ||
            m_leafBudget > (m_options.maxResultMemorySize - kTransferBufferBytes) / resultCopies ||
            m_leafBudget > std::min(finalLimit, acoustic::kMaxCalculationResultBytes) / m_plan.SectionCount()) {
            return CallFailure{ExecutionCode::kUnavailable, "声学原结果、合成、最终编码与传输峰值超过预算", {}};
        }
        m_expected.resize(m_plan.TaskCount());
        m_results.resize(m_plan.TaskCount());
        m_receipts.resize(m_plan.TaskCount());
        return std::nullopt;
    }
    std::optional<CallFailure> Verify()
    {
        if (!m_preparer) {
            return CallFailure{ExecutionCode::kInternal, "计算数据身份尚未冻结", {}};
        }
        if (const auto failure = m_preparer->VerifyData()) {
            return Failure(*failure);
        }
        return std::nullopt;
    }
    std::optional<CallFailure> PrepareRoles(std::size_t sectionIndex, const WorkflowContext& context)
    {
        if (!m_preparer) {
            return CallFailure{ExecutionCode::kInternal, "声学准备尚未初始化", {}};
        }
        auto prepared = m_preparer->Prepare(sectionIndex);
        if (const auto* failure = std::get_if<PreparationFailure>(&prepared)) {
            return Failure(*failure);
        }
        if (const auto failure = CheckStopped(context)) {
            return failure;
        }
        auto& section = std::get<acoustic::PreparedSection>(prepared);
        if (PreparedMemory(section) > 2 * m_environmentBudget) {
            return CallFailure{ExecutionCode::kUnavailable, "实际准备数组容量超过已预留环境峰值", {}};
        }
        const auto roles = m_plan.Sources().size();
        m_inputs.clear();
        m_inputs.reserve(roles);
        for (std::size_t role = 0; role < roles; ++role) {
            if (const auto failure = CheckStopped(context)) {
                return failure;
            }
            if (const auto failure = Verify()) {
                return failure;
            }
            const auto index = sectionIndex * roles + role;
            const auto& source = m_plan.Sources()[role];
            section.input.sourceDepth = source.sourceDepth;
            acoustic::SectionIdentity identity{
                m_id, m_id + "-" + std::to_string(index), sectionIndex, source.sourceRole,
                m_plan.Parameters().bearings[sectionIndex]
            };
            auto encoded = acoustic::SectionCodec::EncodeTask(identity, section.preparation, section.input);
            if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&encoded)) {
                return CallFailure{ExecutionCode::kInvalidArgument, failure->message, {}};
            }
            auto bytes = std::get<std::string>(std::move(encoded));
            if (bytes.size() > 2 * m_environmentBudget ||
                bytes.size() > m_options.maxInputMemorySize / (2 + 2 * m_options.maxCallWindow)) {
                return CallFailure{ExecutionCode::kUnavailable, "实际角色编码超出已预留输入峰值", {}};
            }
            const auto physicalBytes = acoustic::InputContract::ResultBytes(section.input.grid);
            if (!physicalBytes || *physicalBytes + acoustic::kMaxCalculationSectionMetadataBytes > m_leafBudget) {
                return CallFailure{ExecutionCode::kUnavailable, "实际接收网格超过预留结果预算", {}};
            }
            auto effective = section.input.solver;
            section.effective.ApplyTo(effective);
            m_expected[index] = {
                std::move(identity),
                {section.input.frequency, source.sourceDepth, section.input.grid, std::move(effective),
                 section.preparation}
            };
            m_inputs.push_back(std::move(bytes));
            if (const auto failure = CheckStopped(context)) {
                return failure;
            }
        }
        // 两个角色均完成物理检查与编码之后，才允许返回第一份可派发输入。
        m_inputSection = sectionIndex;
        return Verify();
    }
    CallResult<std::string> PrepareInput(std::size_t index, const WorkflowContext& context)
    {
        if (const auto failure = CheckStopped(context)) {
            return *failure;
        }
        const auto roles = m_plan.Sources().size();
        const auto sectionIndex = index / roles;
        const auto role = index % roles;
        if (role == 0) {
            if (const auto failure = PrepareRoles(sectionIndex, context)) {
                return *failure;
            }
        }
        if (!m_inputSection || *m_inputSection != sectionIndex || role >= m_inputs.size()) {
            return CallFailure{ExecutionCode::kInternal, "角色输入与原任务索引不一致", {}};
        }
        if (const auto failure = Verify()) {
            return *failure;
        }
        if (const auto failure = CheckStopped(context)) {
            return *failure;
        }
        auto bytes = std::move(m_inputs[role]);
        if (role + 1 == roles) {
            m_inputs.clear();
            m_inputSection.reset();
        }
        context.ReportProgress({"Calculating", m_completed, m_plan.TaskCount()});
        if (const auto failure = CheckStopped(context)) {
            return *failure;
        }
        if (const auto failure = Verify()) {
            return *failure;
        }
        return bytes;
    }
    std::optional<CallFailure> Consume(std::size_t index, ExecutionOutcome&& result, const WorkflowContext& context)
    {
        if (const auto failure = CheckStopped(context)) {
            return failure;
        }
        if (!result.IsSucceeded()) {
            const auto& failure = std::get<ExecutionFailure>(result.value);
            return CallFailure{
                failure.code, result.message, failure.diagnostics, failure.externalCode, result.ExecutionMayContinue()
            };
        }
        const auto& success = std::get<ExecutionSuccess>(result.value);
        const auto& actual = success.receipt;
        if (actual.target != m_target || actual.operation != acoustic_plugin::kSolveSectionOperation ||
            actual.pluginInstanceId.empty()) {
            return CallFailure{ExecutionCode::kInstanceMismatch, "声学子结果的实际实现回执不匹配", {}};
        }
        if (const auto failure = Verify()) {
            return failure;
        }
        if (success.resultEncoding != PayloadEncoding::kProtobuf) {
            return CallFailure{ExecutionCode::kExecutionFailed, "内部声学结果编码不匹配", {}};
        }
        auto decoded = acoustic::SectionCodec::DecodeResult(success.resultData);
        if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
            return CallFailure{ExecutionCode::kExecutionFailed, failure->message, {}};
        }
        if (const auto failure = acoustic_plugin::AcceptSectionResult(
                std::get<acoustic::SectionResultMessage>(std::move(decoded)), m_expected[index], m_results[index]
            )) {
            return CallFailure{ExecutionCode::kExecutionFailed, failure->message, {}};
        }
        if (const auto failure = Verify()) {
            return failure;
        }
        if (const auto failure = CheckStopped(context)) {
            return failure;
        }
        const auto& identity = m_expected[index].identity;
        m_receipts[index] = {
            identity.sectionIndex, identity.sourceRole,
            identity.taskId,       {actual.target.pluginId, actual.target.version, actual.target.packageDigest},
            actual.operation,      actual.pluginInstanceId
        };
        ++m_completed;
        context.ReportProgress({"Calculating", m_completed, m_plan.TaskCount()});
        return std::nullopt;
    }
    std::string m_id;
    acoustic_plugin::CalculationPlan m_plan;
    acoustic_plugin::EnvironmentOptions m_environment;
    PluginRelease m_target;
    AcousticWorkflowOptions m_options;
    std::size_t m_rootSize;  ///< 单位：字节。
    environment::EnvironmentReader m_reader;
    std::optional<acoustic_plugin::AcousticEnvironmentPreparer> m_preparer;
    std::size_t m_leafBudget = 0;
    std::size_t m_environmentBudget = 0;
    std::size_t m_completed = 0;
    std::optional<std::size_t> m_inputSection;
    std::vector<std::string> m_inputs;
    std::vector<acoustic_plugin::ExpectedSection> m_expected;
    std::vector<std::optional<acoustic::SectionResultMessage>> m_results;
    std::vector<acoustic::SectionExecution> m_receipts;
};
}  // namespace

AcousticWorkflow::AcousticWorkflow(
    PluginRelease target, acoustic_plugin::AcousticDataCatalog catalog, AcousticWorkflowOptions options
)
    : m_target(std::move(target))
    , m_catalog(std::move(catalog))
    , m_options(options)
{
    if (m_options.maxCallWindow == 0 || m_options.maxCallWindow > 4 || m_options.maxInputMemorySize == 0 ||
        m_options.maxResultMemorySize == 0) {
        throw std::invalid_argument("完整声学窗口或内存预算无效");
    }
}
ExecutorOutcome AcousticWorkflow::ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext& context)
{
    if (request.operation != acoustic_plugin::kCalculateOperation || request.inputEncoding != PayloadEncoding::kJson) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "完整声学操作或 JSON 编码不匹配");
    }
    auto decoded = acoustic_plugin::DecodeCalculationRequest(request.inputData);
    if (const auto* failure = std::get_if<acoustic::InputFailure>(&decoded)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    auto input = std::get<acoustic_plugin::CalculationRequest>(std::move(decoded));
    auto planned = acoustic_plugin::PlanCalculation(std::move(input.calculation));
    if (const auto* failure = std::get_if<acoustic::InputFailure>(&planned)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    auto resolved = m_catalog.Resolve(input);
    if (const auto* failure = std::get_if<PreparationFailure>(&resolved)) {
        return Failed(Failure(*failure));
    }
    CalculationSession session(
        context.RootTaskId().empty() ? request.requestId : context.RootTaskId(),
        std::get<acoustic_plugin::CalculationPlan>(std::move(planned)),
        std::get<acoustic_plugin::EnvironmentOptions>(std::move(resolved)), m_target, m_options,
        request.inputData.size()
    );
    return session.Run(context);
}
}  // namespace dcp::plugin
