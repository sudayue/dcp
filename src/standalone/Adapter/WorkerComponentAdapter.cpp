/**
 * @file WorkerComponentAdapter.cpp
 * @brief Standalone WorkerComponent 应用接口适配实现
 */

#include "WorkerComponentAdapter.h"

#include <string_view>

#include <algorithm>
#include <set>
#include <unordered_map>
#include <utility>

#include "WorkerComponent.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {
constexpr std::string_view kModelPluginType = "model";
}  // namespace

WorkerComponentAdapter::WorkerComponentAdapter(std::shared_ptr<WorkerComponent> workerComponent)
    : m_workerComponent(std::move(workerComponent))
{
}

bool WorkerComponentAdapter::Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                                     dcp::plugin::v1::PluginExecuteResponse* response)
{
    if (request == nullptr || response == nullptr ||
        request->route_target_case() != dcp::plugin::v1::PluginExecuteRequest::kPluginId ||
        request->plugin_id().empty()) {
        if (response != nullptr) {
            response->set_code(kPluginErrorMissingParam);
            response->set_message("执行端口只接受 plugin_id 路由");
        }
        return false;
    }
    return m_workerComponent && m_workerComponent->Execute(request, response);
}

std::vector<AlgorithmAvailability> WorkerComponentAdapter::ListAlgorithms() const
{
    std::vector<AlgorithmAvailability> result;
    if (!m_workerComponent) {
        return result;
    }
    const std::vector<std::string> liveAlgorithms = m_workerComponent->ListAlgorithms();
    const std::set<std::string> algorithms(liveAlgorithms.begin(), liveAlgorithms.end());
    result.reserve(algorithms.size());
    for (const auto& algorithm : algorithms) {
        result.push_back({algorithm, 1});
    }
    return result;
}

ModelLookupResult WorkerComponentAdapter::ResolveModel(int modelId) const
{
    if (!m_workerComponent) {
        return {};
    }
    const auto pluginId = m_workerComponent->FindPluginIdById(modelId);
    if (!pluginId.has_value()) {
        return {};
    }
    return {ModelLookupStatus::kResolved, *pluginId};
}

std::vector<ModelDescriptor> WorkerComponentAdapter::ListModels() const
{
    std::unordered_map<int, ModelDescriptor> modelsById;
    if (m_workerComponent) {
        for (const auto& plugin : m_workerComponent->ListLivePluginInfos()) {
            if (plugin.plugin_type() != kModelPluginType || plugin.catalog_id() < 0) {
                continue;
            }
            modelsById.emplace(plugin.catalog_id(),
                               ModelDescriptor{plugin.catalog_id(), plugin.plugin_id(), plugin.model_info()});
        }
    }

    std::vector<ModelDescriptor> result;
    result.reserve(modelsById.size());
    for (auto& modelEntry : modelsById) {
        result.push_back(std::move(modelEntry.second));
    }
    std::sort(result.begin(), result.end(),
              [](const ModelDescriptor& left, const ModelDescriptor& right) { return left.modelId < right.modelId; });
    return result;
}

}  // namespace dcp
