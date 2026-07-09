/**
 * @file PluginRegistry.cpp
 * @brief Worker 侧插件路由表实现
 */

#include "PluginRegistry.h"
#include <optional>

#include "Log/Log.h"

namespace dcp {

bool PluginRegistry::Register(const std::string& pluginId, int port, int catalogId,
                              const std::vector<std::string>& functions)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    // 维护 catalog id -> plugin_id 索引：先清旧映射，再建新映射（catalogId < 0 不建索引）
    auto syncIdIndex = [&](int oldCatalogId) {
        if (oldCatalogId >= 0) {
            auto oldIt = m_idToPlugin.find(oldCatalogId);
            if (oldIt != m_idToPlugin.end() && oldIt->second == pluginId) {
                m_idToPlugin.erase(oldIt);
            }
        }
        if (catalogId >= 0) {
            if (m_idToPlugin.count(catalogId) > 0 && m_idToPlugin[catalogId] != pluginId) {
                WARNLOG("catalog id %d remapped from '%s' to '%s'",
                    catalogId, m_idToPlugin[catalogId].c_str(), pluginId.c_str());
            }
            m_idToPlugin[catalogId] = pluginId;
        }
    };

    auto it = m_routes.find(pluginId);
    if (it != m_routes.end()) {
        if (it->second.port == port) {
            // 同 pluginId + 同 port：幂等重复注册（插件未崩溃，仅重连），同步 catalogId 后直接成功
            syncIdIndex(it->second.catalogId);
            it->second.catalogId = catalogId;
            INFOLOG("idempotent re-register plugin_id=%s port=%d", pluginId.c_str(), port);
            return true;
        }
        // 同 pluginId + 不同 port：视为插件崩溃后重启换端口。
        // 先清旧 function 与 id 索引，再覆盖 port/functions/catalogId，避免陈旧路由阻塞重注册。
        WARNLOG("plugin_id '%s' re-registered with new port %d -> %d", pluginId.c_str(), it->second.port, port);
        for (const auto& func : it->second.functions) {
            auto fit = m_funcToPlugin.find(func);
            if (fit != m_funcToPlugin.end() && fit->second == pluginId) {
                m_funcToPlugin.erase(fit);
            }
        }
        syncIdIndex(it->second.catalogId);
        it->second.port = port;
        it->second.catalogId = catalogId;
        it->second.functions = functions;
    } else {
        PluginRoute route;
        route.pluginId = pluginId;
        route.port = port;
        route.catalogId = catalogId;
        route.functions = functions;
        m_routes[pluginId] = route;
        syncIdIndex(-1);
    }

    for (const auto& func : functions) {
        // function 冲突：后者覆盖前者（最后一个注册的生效）
        if (m_funcToPlugin.count(func) > 0 && m_funcToPlugin[func] != pluginId) {
            WARNLOG("function '%s' remapped from '%s' to '%s'",
                func.c_str(), m_funcToPlugin[func].c_str(), pluginId.c_str());
        }
        m_funcToPlugin[func] = pluginId;
    }

    INFOLOG("registered plugin_id=%s port=%d catalog_id=%d functions=%zu",
        pluginId.c_str(), port, catalogId, functions.size());
    return true;
}

bool PluginRegistry::Unregister(const std::string& pluginId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it == m_routes.end()) {
        WARNLOG("plugin_id '%s' not found for unregister", pluginId.c_str());
        return false;
    }

    // 清理 function 索引
    for (const auto& func : it->second.functions) {
        auto fit = m_funcToPlugin.find(func);
        if (fit != m_funcToPlugin.end() && fit->second == pluginId) {
            m_funcToPlugin.erase(fit);
        }
    }

    // 清理 catalog id 索引
    if (it->second.catalogId >= 0) {
        auto iit = m_idToPlugin.find(it->second.catalogId);
        if (iit != m_idToPlugin.end() && iit->second == pluginId) {
            m_idToPlugin.erase(iit);
        }
    }

    m_routes.erase(it);
    INFOLOG("unregistered plugin_id=%s", pluginId.c_str());
    return true;
}

std::optional<int> PluginRegistry::FindPort(const std::string& pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it == m_routes.end()) {
        return std::nullopt;
    }
    return it->second.port;
}

std::optional<std::string> PluginRegistry::FindPluginByFunction(const std::string& function) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_funcToPlugin.find(function);
    if (it == m_funcToPlugin.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<std::string> PluginRegistry::FindPluginById(int id) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_idToPlugin.find(id);
    if (it == m_idToPlugin.end()) {
        return std::nullopt;
    }
    return it->second;
}
std::vector<PluginRoute> PluginRegistry::ListAll() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    std::vector<PluginRoute> result;
    result.reserve(m_routes.size());
    for (const auto& kv : m_routes) {
        result.push_back(kv.second);
    }
    return result;
}

size_t PluginRegistry::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_routes.size();
}

void PluginRegistry::Clear()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_routes.clear();
    m_funcToPlugin.clear();
    m_idToPlugin.clear();
}

}  // namespace dcp
