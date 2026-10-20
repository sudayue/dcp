#include "ModelPlugin.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include <nlohmann/json.hpp>

#include "ModelContract.h"
#include "ModelLibrary.h"
#include "ModelPackage.h"

namespace dcp::plugin {

namespace {
PluginContract MakeContract(PluginRelease release)
{
    return {std::move(release), {{std::string(kModelOperation), ModelEncoding(), ModelEncoding()}}};
}

PluginPublishedLimits MakePublishedLimits(const ModelPackage& package)
{
    // 既有 Model 发布使用固定的 64 MiB 排队正文上限；无排队时该值不参与准入。
    return {package.maxRunning, package.maxQueued, 64 * 1024 * 1024, package.maxPayloadSize, package.maxResultSize};
}
}  // namespace

ModelPlugin::ModelPlugin(ModelPackage package, PluginRelease release, std::string displayName)
    : Plugin(MakeContract(std::move(release)), std::move(displayName), MakePublishedLimits(package))
    , m_pendingPackage(std::move(package))
{
}

ModelPlugin::~ModelPlugin() = default;

bool ModelPlugin::InitializeResources(const PluginExecutionConfig&, std::string& error)
{
    error.clear();
    if (!m_pendingPackage || m_library) {
        error = "Model 本代动态库已初始化";
        return false;
    }
    m_library = ModelLibrary::Load(*m_pendingPackage, error);
    if (!m_library) {
        return false;
    }
    m_pendingPackage.reset();
    return true;
}

ExecutorOutcome ModelPlugin::Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
{
    using execution_contract::ExecutionCode;

    if (!m_library) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "模型插件资源尚未初始化");
    }

    if (!nlohmann::json::accept(request.inputData)) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "模型输入必须是合法 JSON");
    }
    if (std::chrono::steady_clock::now() >= context.deadline) {
        return ExecutorOutcome::Failed(ExecutionCode::kTimeout, "模型调用前期限已耗尽");
    }
    if (context.stopRequested && context.stopRequested()) {
        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "模型调用前已请求停止");
    }
    // 包上限与实例启用操作上限均为固定配置；较小实例配置也约束 cstr 的扫描范围。
    auto result =
        m_library->Invoke(request.inputData, std::min(PublishedLimits().maxResultBytes, context.maxResultSize));
    if (!result.IsSucceeded()) {
        return result;
    }
    if (!nlohmann::json::accept(std::get<ExecutorSuccess>(result.value).result)) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "模型成功结果不符合 model.json 合法 JSON 合同");
    }
    return result;
}

}  // namespace dcp::plugin
