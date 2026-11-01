#include "ModelPlugin.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "ModelContract.h"
#include "ModelLibrary.h"
#include "ModelPackage.h"
#include "infra/log/Log.h"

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
    const auto startedAt = std::chrono::steady_clock::now();
    INFOLOG("模型计算开始：plugin_id=%s request_id=%s", Contract().release.pluginId.c_str(), request.requestId.c_str());
    const auto calculate = [&]() -> ExecutorOutcome {
        if (!m_library) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "模型插件资源尚未初始化");
        }
        if (!nlohmann::json::accept(request.Input())) {
            return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "模型输入必须是合法 JSON");
        }
        if (std::chrono::steady_clock::now() >= context.deadline) {
            return ExecutorOutcome::Failed(ExecutionCode::kTimeout, "模型调用前期限已耗尽");
        }
        if (context.StopRequested()) {
            return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "模型调用前已请求停止");
        }
        // 包上限与实例启用操作上限均为固定配置；较小实例配置也约束 cstr 的扫描范围。
        auto result =
            m_library->Invoke(request.Input(), std::min(PublishedLimits().maxResultBytes, context.maxResultSize));
        request.ReleaseInput();
        if (!result.IsSucceeded()) {
            return result;
        }
        const auto& output = std::get<ExecutorSuccess>(result.value).result;
        if (!nlohmann::json::accept(output)) {
            return ExecutorOutcome::Failed(
                ExecutionCode::kExecutionFailed, "模型成功结果不符合 model.json 合法 JSON 合同"
            );
        }
        return result;
    };
    auto result = calculate();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
    if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&result.value)) {
        const auto externalCode = failure->externalCode ? std::to_string(*failure->externalCode) : "未提供";
        ERRLOG(
            "模型计算失败：plugin_id=%s request_id=%s 耗时=%lldms code=%d return_code=%s message_bytes=%zu "
            "diagnostic_bytes=%zu",
            Contract().release.pluginId.c_str(), request.requestId.c_str(), static_cast<long long>(elapsedMs),
            static_cast<int>(failure->code), externalCode.c_str(), result.message.size(), failure->diagnostics.size()
        );
    } else {
        INFOLOG(
            "模型计算完成：plugin_id=%s request_id=%s 耗时=%lldms", Contract().release.pluginId.c_str(),
            request.requestId.c_str(), static_cast<long long>(elapsedMs)
        );
    }
    return result;
}

}  // namespace dcp::plugin
