#include "AcousticWorkflow.h"

#include <chrono>
#include <new>
#include <stdexcept>
#include <utility>
#include <variant>

#include "CalculationSession.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "request/CalculationJson.h"

namespace dcp::plugin {
using namespace execution_contract;

void AcousticWorkflowOptions::Validate() const
{
    const auto maximumTimeout =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::duration::max() / 2).count();
    if (maxCallWindow == 0 || maxCallWindow > 4 || maxInputMemorySize == 0 || maxResultMemorySize == 0 ||
        caseTimeout == 0 || caseTimeout > static_cast<std::uint64_t>(maximumTimeout)) {
        throw std::invalid_argument("完整声学窗口、容量或工况期限无效");
    }
}
AcousticWorkflow::AcousticWorkflow(
    PluginRelease target, acoustic_plugin::AcousticDataCatalog catalog, AcousticWorkflowOptions options
)
    : m_target(std::move(target))
    , m_catalog(std::move(catalog))
    , m_options(options)
{
    m_options.Validate();
}
ExecutorOutcome AcousticWorkflow::ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext& context)
{
    if (request.operation != acoustic_plugin::kCalculateOperation || request.inputEncoding != PayloadEncoding::kJson) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "完整声学操作或JSON编码不匹配");
    }
    if (request.inputData.capacity() + 1 > m_options.maxInputMemorySize / 2) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学根正文超过输入准备容量");
    }
    try {
        auto decoded = acoustic_plugin::DecodeCalculationRequest(request.inputData);
        if (const auto* failure = std::get_if<acoustic::InputFailure>(&decoded)) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, failure->message);
        }
        CalculationSession session(
            request, std::get<acoustic_plugin::AcousticInput>(std::move(decoded)), m_catalog, m_target, m_options
        );
        return session.Run(context);
    } catch (const std::bad_alloc&) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学完整会话内存分配失败");
    }
}
}  // namespace dcp::plugin
