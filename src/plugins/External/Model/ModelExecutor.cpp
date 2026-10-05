#include "ModelExecutor.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "ModelLibrary.h"
#include "ModelPackage.h"
#include "common/Json/JsonObjectText.h"

namespace dcp::plugin {

struct ModelExecutor::Impl
{
    ModelPackage package;
    std::unique_ptr<ModelLibrary> library;
};

ModelExecutor::ModelExecutor(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

ModelExecutor::~ModelExecutor() = default;

std::unique_ptr<ModelExecutor> ModelExecutor::Load(ModelPackage package, std::string& error)
{
    auto library = ModelLibrary::Load(package, error);
    if (!library) {
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    impl->package = std::move(package);
    impl->library = std::move(library);
    return std::unique_ptr<ModelExecutor>(new ModelExecutor(std::move(impl)));
}

execution_contract::ExecutionOutcome ModelExecutor::Execute(
    const ExecutionRequest& request, const PluginExecutionContext& context
)
{
    using execution_contract::ExecutionCode;
    using execution_contract::ExecutionOutcome;
    if (request.operation != "model.invoke" || request.input.schemaId != "model.json" ||
        request.input.schemaVersion != 1 || request.input.encoding != execution_contract::PayloadEncoding::kJson) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "不支持的模型执行合同");
    }
    if (request.input.data.size() > m_impl->package.maxPayloadBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "请求载荷超过插件限制");
    }
    if (!common::IsJsonObjectText(request.input.data)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "模型输入必须是 JSON object");
    }
    if (std::chrono::steady_clock::now() >= context.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "模型调用前期限已耗尽");
    }
    if (context.stopRequested && context.stopRequested()) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "模型调用前已请求停止");
    }
    auto result =
        m_impl->library->Invoke(request.input.data, std::min(m_impl->package.maxResultBytes, context.maxResultBytes));
    if (!result.IsSucceeded()) {
        return result;
    }
    if (!common::IsJsonObjectText(result.ResultData())) {
        return ExecutionOutcome::Failed(
            ExecutionCode::kExecutionFailed, "模型成功结果不符合 model.json JSON object 合同"
        );
    }
    const auto message = result.Message();
    execution_contract::ExecutionPayload output{
        "model.json", 1, execution_contract::PayloadEncoding::kJson, std::move(result).TakeResultData()
    };
    return ExecutionOutcome::Succeeded(std::move(output), message);
}

const std::string& ModelExecutor::RuntimeVersion() const noexcept
{
    return m_impl->package.runtimeVersion;
}

const std::string& ModelExecutor::ModelName() const noexcept
{
    return m_impl->package.normalizedName;
}

std::size_t ModelExecutor::MaxPayloadBytes() const noexcept
{
    return m_impl->package.maxPayloadBytes;
}

std::size_t ModelExecutor::MaxResultBytes() const noexcept
{
    return m_impl->package.maxResultBytes;
}

std::size_t ModelExecutor::MaxConcurrency() const noexcept
{
    return m_impl->package.maxRunning;
}

std::size_t ModelExecutor::MaxQueueDepth() const noexcept
{
    return m_impl->package.maxQueued;
}

}  // namespace dcp::plugin
