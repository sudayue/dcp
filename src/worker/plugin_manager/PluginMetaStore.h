/**
 * @file PluginMetaStore.h
 * @brief 运行时插件元数据存储 — plugin_id → model_info
 *
 * 独立于 PluginRegistry（路由表），仅存储上报了 model_info 的插件。
 * 数据来源为 RegisterModel RPC；当前仅 ZIP 插件填充 model_info，源码构建插件留空。
 * PluginMetaStore 自身保证数据纯度：Register 拒绝 modelInfoJson 为空的条目。
 *
 * 线程安全（bthread::Mutex）。
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_META_STORE_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_META_STORE_H

#include <bthread/mutex.h>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "plugin/PluginMeta.h"

namespace dcp {

/**
 * @class PluginMetaStore
 * @brief 线程安全的运行时插件元数据存储
 *
 * 数据来源：
 *   插件进程运行时通过 RegisterModel RPC 注册（plugin_id/catalog 由插件进程
 *   从 model_info.json 计算）。ZIP 插件由 model_loader 填充，源码构建插件当前
 *   不上报 model_info。框架侧不再启动期预注册。
 *
 * 存储层保证：所有条目均有非空的 modelInfoJson，查询侧无需过滤。
 */
class PluginMetaStore
{
public:
    PluginMetaStore() = default;
    ~PluginMetaStore() = default;

    PluginMetaStore(const PluginMetaStore&) = delete;
    PluginMetaStore& operator=(const PluginMetaStore&) = delete;

    /**
     * @brief 注册插件元数据
     *
     * 同 pluginId 重复注册时更新（支持启动扫描预注册 + 运行时更新）。
     *
     * @param pluginId  SHA256(model_info.json)[:12]
     * @param id        catalog JSON models[].id（如 5），无 catalog 时 -1
     * @param modelInfoJson model_info.json 原文
     * @return true 注册成功，false modelInfoJson 为空
     */
    bool Register(const std::string& pluginId, int id,
                  const std::string& modelInfoJson);

    /**
     * @brief 注销插件元数据
     * @return true 找到并移除，false 未找到
     */
    bool Unregister(const std::string& pluginId);

    /**
     * @brief 列出所有已注册的插件元数据
     *
     * 返回的条目保证 modelInfoJson 非空，查询侧无需过滤。
     */
    std::vector<PluginMeta> ListAll() const;

    /**
     * @brief 根据 catalog id 反向查找 plugin_id
     * @return 找到返回 plugin_id，未找到返回 nullopt
     */
    std::optional<std::string> FindPluginIdById(int id) const;

    /**
     * @brief 已注册插件数量
     */
    size_t Count() const;

private:
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, PluginMeta> m_metas;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_META_STORE_H
