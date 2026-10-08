#include "AcousticWorkflow.h"

#include <algorithm>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "Protocol/Acoustic/CalculationCodec.h"
#include "Protocol/Acoustic/CalculationJson.h"
#include "Protocol/Acoustic/SectionCodec.h"
#include "acoustic/Contract/ResultAssembler.h"
#include "acoustic/Preparation/AcousticEnvironmentPreparer.h"

namespace dcp::plugin {
namespace {
using namespace execution_contract;
using acoustic::PreparationFailure;
constexpr std::size_t kTransferBufferBytes = 4 * 1024 * 1024;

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
ExecutionOutcome Failed(const CallFailure& failure)
{
    return ExecutionOutcome::Failed(
        failure.code, failure.message, failure.diagnostics, failure.externalCode, failure.executionMayContinue
    );
}
std::size_t PreparedMemory(const acoustic::PreparedSection& prepared)
{
    const auto& medium = prepared.input.medium;
    return sizeof(double) * (medium.soundSpeed.speedMps.capacity() + medium.soundSpeed.rangeM.capacity() +
                             medium.soundSpeed.depthM.capacity() + medium.bathymetry.rangeM.capacity() +
                             medium.bathymetry.waterDepthM.capacity() + medium.bottomRangeM.capacity()) +
           sizeof(acoustic::BottomMaterial) * medium.bottomMaterials.capacity() +
           acoustic::kMaxCalculationSectionMetadataBytes;
}
OperationRef<std::string, acoustic::SectionResultMessage> SectionOperation(
    const ExecutionTarget& target, std::size_t leafBudget
)
{
    OperationRef<std::string, acoustic::SectionResultMessage> operation;
    operation.target = target;
    operation.operation = acoustic::kSolveSectionOperation;
    operation.maxResultBytes = leafBudget;
    operation.encode = [](std::string bytes) -> CallResult<ExecutionPayload> {
        return ExecutionPayload{
            std::string(acoustic::kSectionTaskSchema), 1, PayloadEncoding::kProtobuf, std::move(bytes)
        };
    };
    operation.decode = [](ExecutionPayload payload) -> CallResult<acoustic::SectionResultMessage> {
        if (!payload.IsInline() || payload.schemaId != acoustic::kSectionResultSchema || payload.schemaVersion != 1 ||
            payload.encoding != PayloadEncoding::kProtobuf) {
            return CallFailure{ExecutionCode::kExecutionFailed, "内部声学结果schema不匹配", {}};
        }
        auto decoded = acoustic::SectionCodec::DecodeResult(payload.InlineData());
        if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&decoded)) {
            return CallFailure{ExecutionCode::kExecutionFailed, failure->message, {}};
        }
        return std::get<acoustic::SectionResultMessage>(std::move(decoded));
    };
    return operation;
}

/** 一次有效计算的拥有状态。Call的用户闭包只在父activity中借用此对象，RPC回调不保存它。 */
class CalculationSession final
{
public:
    CalculationSession(
        std::string id, acoustic::CalculationPlan plan, acoustic::EnvironmentOptions environment,
        ExecutionTarget target, AcousticWorkflowOptions options, std::size_t rootBytes
    )
        : m_id(std::move(id))
        , m_plan(std::move(plan))
        , m_environment(std::move(environment))
        , m_target(std::move(target))
        , m_options(options)
        , m_rootBytes(rootBytes)
    {
    }
    ExecutionOutcome Run(const WorkflowContext& context)
    {
        context.ReportProgress({"Preparing", 0, m_plan.TaskCount()});
        if (const auto failure = Initialize(context.MaxResultBytes())) {
            return Failed(*failure);
        }
        const auto operation = SectionOperation(m_target, m_leafBudget);
        std::vector<std::size_t> workItems(m_plan.TaskCount());
        std::iota(workItems.begin(), workItems.end(), 0);
        const auto summary = context.Call(
            operation, workItems, [&](std::size_t taskIndex) { return PrepareInput(taskIndex, context); },
            [&](std::size_t index, CallResult<CompletedCall<acoustic::SectionResultMessage>> result) {
                return Consume(index, std::move(result), context);
            },
            {m_options.maxCallWindow, CallFailurePolicy::kStopPending}
        );
        for (const auto& item : summary.items) {
            if (const auto* failure = std::get_if<CallFailure>(&item)) {
                return Failed(*failure);
            }
            if (std::holds_alternative<CallNotDispatched>(item)) {
                return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "声学集合未完成全部必需派发");
            }
        }
        if (const auto failure = Verify()) {
            return Failed(*failure);
        }
        context.ReportProgress({"Assembling", m_plan.TaskCount(), m_plan.TaskCount()});
        auto assembled = acoustic::AssembleResults(
            m_id, {m_target.pluginId, m_target.version, m_target.packageDigest}, std::move(m_results), m_plan
        );
        if (const auto* failure = std::get_if<acoustic::ResultFailure>(&assembled)) {
            return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
        }
        auto result = std::get<acoustic::TlResult>(std::move(assembled));
        result.executions = std::move(m_receipts);
        context.ReportProgress({"Encoding", m_plan.TaskCount(), m_plan.TaskCount()});
        const auto maximum = std::min(context.MaxResultBytes(), acoustic::kMaxCalculationResultBytes);
        auto encoded = acoustic::EncodeCalculationResult(result, maximum);
        if (const auto* failure = std::get_if<acoustic::CalculationCodecFailure>(&encoded)) {
            return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, failure->message);
        }
        if (const auto failure = Verify()) {
            return Failed(*failure);
        }
        // Complete由平台最终存储原子发布产生；这里仅交付拥有结果。
        return ExecutionOutcome::Succeeded(ExecutionPayload{
            std::string(acoustic::kCalculationResultSchema), 1, PayloadEncoding::kProtobuf,
            std::get<std::string>(std::move(encoded))
        });
    }

private:
    std::optional<CallFailure> Initialize(std::size_t finalLimit)
    {
        auto frozen = acoustic::AcousticDataSnapshot::Freeze(m_reader, m_environment);
        if (const auto* failure = std::get_if<PreparationFailure>(&frozen)) {
            return Failure(*failure);
        }
        m_snapshot = std::get<acoustic::AcousticDataSnapshot>(std::move(frozen));
        auto created = acoustic::AcousticEnvironmentPreparer::Create(m_reader, m_environment, m_plan);
        if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
            return Failure(*failure);
        }
        m_preparer.emplace(std::get<acoustic::AcousticEnvironmentPreparer>(std::move(created)));
        auto& preparer = m_preparer.value();
        auto resultBytes = preparer.EstimateResultBytes();
        auto environmentBytes = preparer.EstimateEnvironmentBytes();
        if (const auto* failure = std::get_if<PreparationFailure>(&resultBytes)) {
            return Failure(*failure);
        }
        if (const auto* failure = std::get_if<PreparationFailure>(&environmentBytes)) {
            return Failure(*failure);
        }
        m_leafBudget = std::get<std::size_t>(resultBytes) + acoustic::kMaxCalculationSectionMetadataBytes;
        if (m_leafBudget > acoustic::kMaxSectionResultBytes) {
            return CallFailure{ExecutionCode::kUnavailable, "声学断面结果预留超过32MiB", {}};
        }
        // 准备/原点扩列/protobuf编码峰值四份；protobuf材料字段最多按两倍环境数组预留，
        // 窗口每项覆盖编码输入与实际传输副本。实际capacity及编码长度在派发前复核。
        const auto inputCopies = 4 + 4 * m_options.maxCallWindow;
        const auto environmentBudget =
            std::get<std::size_t>(environmentBytes) + acoustic::kMaxCalculationSectionMetadataBytes;
        if (m_rootBytes > m_options.maxInputMemoryBytes / 2 ||
            environmentBudget > (m_options.maxInputMemoryBytes - 2 * m_rootBytes) / inputCopies) {
            return CallFailure{ExecutionCode::kUnavailable, "声学准备、角色编码与传输输入峰值超过预算", {}};
        }
        m_environmentBudget = environmentBudget;
        // 原角色结果、最终编码、窗口结果与解码三份尾部，另保留四路分块传输缓冲。
        const auto resultCopies = m_plan.TaskCount() + m_plan.SectionCount() + m_options.maxCallWindow + 3;
        if (m_options.maxResultMemoryBytes <= kTransferBufferBytes ||
            m_leafBudget > (m_options.maxResultMemoryBytes - kTransferBufferBytes) / resultCopies ||
            m_leafBudget > std::min(finalLimit, acoustic::kMaxCalculationResultBytes) / m_plan.SectionCount()) {
            return CallFailure{ExecutionCode::kUnavailable, "声学原结果、合成、最终编码与传输峰值超过预算", {}};
        }
        if (const auto failure = Verify()) {
            return failure;
        }
        m_expected.resize(m_plan.TaskCount());
        m_results.resize(m_plan.TaskCount());
        m_receipts.resize(m_plan.TaskCount());
        return std::nullopt;
    }
    std::optional<CallFailure> Verify()
    {
        if (!m_snapshot) {
            return CallFailure{ExecutionCode::kInternal, "计算数据身份尚未冻结", {}};
        }
        if (const auto failure = m_snapshot->Verify(m_reader)) {
            return Failure(*failure);
        }
        return std::nullopt;
    }
    std::optional<CallFailure> PrepareRoles(std::size_t sectionIndex)
    {
        if (const auto failure = Verify()) {
            return failure;
        }
        if (!m_preparer) {
            return CallFailure{ExecutionCode::kInternal, "声学准备尚未初始化", {}};
        }
        auto prepared = m_preparer->Prepare(m_plan.Parameters().bearingsDeg[sectionIndex]);
        if (const auto* failure = std::get_if<PreparationFailure>(&prepared)) {
            return Failure(*failure);
        }
        auto& section = std::get<acoustic::PreparedSection>(prepared);
        if (PreparedMemory(section) > 2 * m_environmentBudget) {
            return CallFailure{ExecutionCode::kUnavailable, "实际准备数组容量超过已预留环境峰值", {}};
        }
        const auto roles = m_plan.Sources().size();
        m_inputs.clear();
        m_inputs.reserve(roles);
        for (std::size_t role = 0; role < roles; ++role) {
            const auto index = sectionIndex * roles + role;
            const auto& source = m_plan.Sources()[role];
            section.input.sourceDepthM = source.sourceDepthM;
            acoustic::SectionIdentity identity{
                m_id, m_id + "-" + std::to_string(index), sectionIndex, source.sourceRole,
                m_plan.Parameters().bearingsDeg[sectionIndex]
            };
            auto encoded = acoustic::SectionCodec::EncodeTask(identity, section.preparation, section.input);
            if (const auto* failure = std::get_if<acoustic::SectionCodecFailure>(&encoded)) {
                return CallFailure{ExecutionCode::kInvalidArgument, failure->message, {}};
            }
            auto bytes = std::get<std::string>(std::move(encoded));
            if (bytes.size() > 2 * m_environmentBudget ||
                bytes.size() > m_options.maxInputMemoryBytes / (2 + 2 * m_options.maxCallWindow)) {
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
                {section.input.frequencyHz, source.sourceDepthM, section.input.grid, std::move(effective),
                 section.preparation}
            };
            m_inputs.push_back(std::move(bytes));
        }
        // 两个角色均完成物理检查与编码之后，才允许返回第一份可派发输入。
        m_inputSection = sectionIndex;
        return Verify();
    }
    CallResult<std::string> PrepareInput(std::size_t index, const WorkflowContext& context)
    {
        if (context.StopRequested()) {
            return CallFailure{ExecutionCode::kCancelled, "完整声学计算已请求取消", {}};
        }
        const auto roles = m_plan.Sources().size();
        const auto sectionIndex = index / roles;
        const auto role = index % roles;
        if (role == 0) {
            if (const auto failure = PrepareRoles(sectionIndex)) {
                return *failure;
            }
        }
        if (!m_inputSection || *m_inputSection != sectionIndex || role >= m_inputs.size()) {
            return CallFailure{ExecutionCode::kInternal, "角色输入与原任务索引不一致", {}};
        }
        auto bytes = std::move(m_inputs[role]);
        if (role + 1 == roles) {
            m_inputs.clear();
            m_inputSection.reset();
        }
        context.ReportProgress({"Calculating", m_completed, m_plan.TaskCount()});
        return bytes;
    }
    std::optional<CallFailure> Consume(
        std::size_t index, CallResult<CompletedCall<acoustic::SectionResultMessage>> result,
        const WorkflowContext& context
    )
    {
        if (const auto* failure = std::get_if<CallFailure>(&result)) {
            return *failure;
        }
        auto completed = std::get<CompletedCall<acoustic::SectionResultMessage>>(std::move(result));
        const auto& actual = completed.receipt;
        if (actual.target.pluginId != m_target.pluginId || actual.target.version != m_target.version ||
            actual.target.packageDigest != m_target.packageDigest ||
            actual.operation != acoustic::kSolveSectionOperation || actual.pluginInstanceId.empty()) {
            return CallFailure{ExecutionCode::kInstanceMismatch, "声学子结果的实际实现回执不匹配", {}};
        }
        if (const auto failure = Verify()) {
            return failure;
        }
        if (const auto failure =
                acoustic::AcceptSectionResult(std::move(completed.value), m_expected[index], m_results[index])) {
            return CallFailure{ExecutionCode::kExecutionFailed, failure->message, {}};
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
    acoustic::CalculationPlan m_plan;
    acoustic::EnvironmentOptions m_environment;
    ExecutionTarget m_target;
    AcousticWorkflowOptions m_options;
    std::size_t m_rootBytes;
    environment::EnvironmentReader m_reader;
    std::optional<acoustic::AcousticDataSnapshot> m_snapshot;
    std::optional<acoustic::AcousticEnvironmentPreparer> m_preparer;
    std::size_t m_leafBudget = 0;
    std::size_t m_environmentBudget = 0;
    std::size_t m_completed = 0;
    std::optional<std::size_t> m_inputSection;
    std::vector<std::string> m_inputs;
    std::vector<acoustic::ExpectedSection> m_expected;
    std::vector<std::optional<acoustic::SectionResultMessage>> m_results;
    std::vector<acoustic::SectionExecution> m_receipts;
};
}  // namespace

AcousticWorkflow::AcousticWorkflow(
    ExecutionTarget target, acoustic::AcousticDataCatalog catalog, AcousticWorkflowOptions options
)
    : m_target(std::move(target))
    , m_catalog(std::move(catalog))
    , m_options(options)
{
    if (m_options.maxCallWindow == 0 || m_options.maxCallWindow > 4 || m_options.maxInputMemoryBytes == 0 ||
        m_options.maxResultMemoryBytes == 0) {
        throw std::invalid_argument("完整声学窗口或内存预算无效");
    }
}
ExecutionOutcome AcousticWorkflow::ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext& context)
{
    if (request.operation != acoustic::kCalculateOperation || !request.input.IsInline() ||
        request.input.schemaId != acoustic::kCalculationRequestSchema || request.input.schemaVersion != 1 ||
        request.input.encoding != PayloadEncoding::kJson) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "完整声学操作或JSON schema不匹配");
    }
    auto decoded = acoustic::DecodeCalculationRequest(request.input.InlineData());
    if (const auto* failure = std::get_if<acoustic::InputFailure>(&decoded)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    auto input = std::get<acoustic::CalculationRequest>(std::move(decoded));
    auto planned = acoustic::PlanCalculation(std::move(input.calculation));
    if (const auto* failure = std::get_if<acoustic::InputFailure>(&planned)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
    }
    auto resolved = m_catalog.Resolve(input);
    if (const auto* failure = std::get_if<PreparationFailure>(&resolved)) {
        return Failed(Failure(*failure));
    }
    CalculationSession session(
        request.scope ? request.scope->rootTaskId : request.requestId,
        std::get<acoustic::CalculationPlan>(std::move(planned)),
        std::get<acoustic::EnvironmentOptions>(std::move(resolved)), m_target, m_options, request.input.ByteSize()
    );
    return session.Run(context);
}
}  // namespace dcp::plugin
