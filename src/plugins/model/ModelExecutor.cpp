
#include "ModelExecutor.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include <nlohmann/json.hpp>

#include "ModelLibrary.h"
#include "ModelPackage.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;

struct ModelExecutor::Impl
{
    std::size_t maxPayloadBytes;
    std::size_t maxResultBytes;
    std::unique_ptr<ModelLibrary> library;
};

ModelExecutor::ModelExecutor(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

ModelExecutor::~ModelExecutor() = default;

std::unique_ptr<ModelExecutor> ModelExecutor::Load(const ModelPackage& package, std::string& error)
{
    auto library = ModelLibrary::Load(package, error);
    if (!library) {
        return nullptr;
    }
    auto impl = std::make_unique<Impl>(Impl{package.maxPayloadBytes, package.maxResultBytes, std::move(library)});
    return std::unique_ptr<ModelExecutor>(new ModelExecutor(std::move(impl)));
}

execution_contract::ExecutionOutcome ModelExecutor::Execute(
    const ExecutionRequest& request, const PluginExecutionContext& context
)
{
    using execution_contract::ExecutionCode;
    using execution_contract::ExecutionOutcome;
    if (request.operation != "model.invoke" || request.input.SchemaId() != "model.json" ||
        request.input.SchemaVersion() != 1 || request.input.Encoding() != execution_contract::PayloadEncoding::kJson) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "不支持的模型执行合同");
    }
    if (request.input.ByteSize() > m_impl->maxPayloadBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "请求载荷超过插件限制");
    }
    if (!nlohmann::json::accept(request.input.InlineData())) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "模型输入必须是合法 JSON");
    }
    if (std::chrono::steady_clock::now() >= context.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "模型调用前期限已耗尽");
    }
    if (context.stopRequested && context.stopRequested()) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "模型调用前已请求停止");
    }
    auto result =
        m_impl->library->Invoke(request.input.InlineData(), std::min(m_impl->maxResultBytes, context.maxResultBytes));
    if (!result.IsSucceeded()) {
        return result;
    }
    if (!nlohmann::json::accept(std::get<ExecutionSuccess>(result.value).result.InlineData())) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kExecutionFailed, "模型成功结果不符合 model.json 合法 JSON 合同"
        );
    }
    const auto message = result.message;
    execution_contract::ExecutionPayload output{
        "model.json", 1, execution_contract::PayloadEncoding::kJson, std::move(result).TakeResultData()
    };
    return ExecutionOutcome::Succeeded(std::move(output), message);
}

}  // namespace dcp::plugin
