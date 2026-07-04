/**
 * @file ModelRegistry.cpp
 * @brief Worker 侧模型路由表实现
 */

#include "ModelRegistry.h"
#include <optional>

#include "utils/log.h"

namespace dcp {

bool ModelRegistry::Register(const std::string& pluginId, int port,
                              const std::vector<std::string>& functions)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it != m_routes.end()) {
        if (it->second.port == port) {
            // 同 pluginId + 同 port：幂等重复注册（插件未崩溃，仅重连），直接成功
            INFOLOG("ModelRegistry: idempotent re-register model_id=%s port=%d", pluginId.c_str(), port);
            return true;
        }
        // 同 pluginId + 不同 port：视为插件崩溃后重启换端口。
        // 先清旧 function 索引，再覆盖 port/functions，避免陈旧路由阻塞重注册。
        WARNLOG("ModelRegistry: model_id '%s' re-registered with new port %d -> %d (crash recovery)",
                pluginId.c_str(), it->second.port, port);
        for (const auto& func : it->second.functions) {
            auto fit = m_funcToModel.find(func);
            if (fit != m_funcToModel.end() && fit->second == pluginId) {
                m_funcToModel.erase(fit);
            }
        }
        it->second.port = port;
        it->second.functions = functions;
    } else {
        ModelRoute route;
        route.pluginId = pluginId;
        route.port = port;
        route.functions = functions;
        m_routes[pluginId] = route;
    }

    for (const auto& func : functions) {
        // function 冲突：后者覆盖前者（最后一个注册的生效）
        if (m_funcToModel.count(func) > 0 && m_funcToModel[func] != pluginId) {
            WARNLOG("ModelRegistry: function '%s' remapped from '%s' to '%s'",
                    func.c_str(), m_funcToModel[func].c_str(), pluginId.c_str());
        }
        m_funcToModel[func] = pluginId;
    }

    INFOLOG("ModelRegistry: registered model_id=%s port=%d functions=%zu",
            pluginId.c_str(), port, functions.size());
    return true;
}

bool ModelRegistry::Unregister(const std::string& pluginId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it == m_routes.end()) {
        WARNLOG("ModelRegistry: model_id '%s' not found for unregister", pluginId.c_str());
        return false;
    }

    // 清理 function 索引
    for (const auto& func : it->second.functions) {
        auto fit = m_funcToModel.find(func);
        if (fit != m_funcToModel.end() && fit->second == pluginId) {
            m_funcToModel.erase(fit);
        }
    }

    m_routes.erase(it);
    INFOLOG("ModelRegistry: unregistered model_id=%s", pluginId.c_str());
    return true;
}

std::optional<int> ModelRegistry::FindPort(const std::string& pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_routes.find(pluginId);
    if (it == m_routes.end()) {
        return std::nullopt;
    }
    return it->second.port;
}

std::optional<std::string> ModelRegistry::FindModelByFunction(const std::string& function) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    auto it = m_funcToModel.find(function);
    if (it == m_funcToModel.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::vector<ModelRoute> ModelRegistry::ListAll() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);

    std::vector<ModelRoute> result;
    result.reserve(m_routes.size());
    for (const auto& kv : m_routes) {
        result.push_back(kv.second);
    }
    return result;
}

size_t ModelRegistry::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_routes.size();
}

void ModelRegistry::Clear()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_routes.clear();
    m_funcToModel.clear();
}

}  // namespace dcp
