/**
 * @file PluginRegistry.cpp
 * @brief Worker 侧插件路由表实现
 */

#include "PluginRegistry.h"
#include <optional>

#include "utils/log.h"

namespace dcp {

bool PluginRegistry::Register(const std::string& pluginId, int port,
                              const std::vector<std::string>& functions)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it != m_routes.end()) {
        if (it->second.port == port) {
            // 同 pluginId + 同 port：幂等重复注册（插件未崩溃，仅重连），直接成功
            INFOLOG("PluginRegistry: idempotent re-register plugin_id=%s port=%d", pluginId.c_str(), port);
            return true;
        }
        // 同 pluginId + 不同 port：视为插件崩溃后重启换端口。
        // 先清旧 function 索引，再覆盖 port/functions，避免陈旧路由阻塞重注册。
        WARNLOG("PluginRegistry: plugin_id '%s' re-registered with new port %d -> %d (crash recovery)",
                pluginId.c_str(), it->second.port, port);
        for (const auto& func : it->second.functions) {
            auto fit = m_funcToPlugin.find(func);
            if (fit != m_funcToPlugin.end() && fit->second == pluginId) {
                m_funcToPlugin.erase(fit);
            }
        }
        it->second.port = port;
        it->second.functions = functions;
    } else {
        PluginRoute route;
        route.pluginId = pluginId;
        route.port = port;
        route.functions = functions;
        m_routes[pluginId] = route;
    }

    for (const auto& func : functions) {
        // function 冲突：后者覆盖前者（最后一个注册的生效）
        if (m_funcToPlugin.count(func) > 0 && m_funcToPlugin[func] != pluginId) {
            WARNLOG("PluginRegistry: function '%s' remapped from '%s' to '%s'",
                    func.c_str(), m_funcToPlugin[func].c_str(), pluginId.c_str());
        }
        m_funcToPlugin[func] = pluginId;
    }

    INFOLOG("PluginRegistry: registered plugin_id=%s port=%d functions=%zu",
            pluginId.c_str(), port, functions.size());
    return true;
}

bool PluginRegistry::Unregister(const std::string& pluginId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it == m_routes.end()) {
        WARNLOG("PluginRegistry: plugin_id '%s' not found for unregister", pluginId.c_str());
        return false;
    }

    // 清理 function 索引
    for (const auto& func : it->second.functions) {
        auto fit = m_funcToPlugin.find(func);
        if (fit != m_funcToPlugin.end() && fit->second == pluginId) {
            m_funcToPlugin.erase(fit);
        }
    }

    m_routes.erase(it);
    INFOLOG("PluginRegistry: unregistered plugin_id=%s", pluginId.c_str());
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
}

}  // namespace dcp
