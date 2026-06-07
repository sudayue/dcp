/**
 * @file PluginMetaStore.cpp
 * @brief ZIP 插件元数据存储实现
 */

#include "PluginMetaStore.h"

#include "utils/log.h"

namespace dcp {

bool PluginMetaStore::Register(const std::string& pluginId,
                               const std::string& id,
                               const std::string& modelInfoJson)
{
    if (modelInfoJson.empty()) {
        DBGLOG("PluginMetaStore: rejected empty modelInfoJson for plugin_id=%s", pluginId.c_str());
        return false;  // 拒绝空条目，保证存储层数据纯度
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);

    bool isUpdate = m_metas.count(pluginId) > 0;
    m_metas[pluginId] = {pluginId, id, modelInfoJson};

    if (isUpdate) {
        INFOLOG("PluginMetaStore: updated plugin_id=%s id=%s", pluginId.c_str(), id.c_str());
    } else {
        INFOLOG("PluginMetaStore: registered plugin_id=%s id=%s", pluginId.c_str(), id.c_str());
    }
    return true;
}

bool PluginMetaStore::Unregister(const std::string& pluginId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_metas.find(pluginId);
    if (it == m_metas.end()) {
        WARNLOG("PluginMetaStore: plugin_id '%s' not found for unregister", pluginId.c_str());
        return false;
    }

    m_metas.erase(it);
    INFOLOG("PluginMetaStore: unregistered plugin_id=%s", pluginId.c_str());
    return true;
}

std::vector<PluginMeta> PluginMetaStore::ListAll() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    std::vector<PluginMeta> result;
    result.reserve(m_metas.size());
    for (const auto& [id, meta] : m_metas) {
        result.push_back(meta);
    }
    return result;
}

size_t PluginMetaStore::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_metas.size();
}

}  // namespace dcp
