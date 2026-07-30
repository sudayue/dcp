/**
 * @file PluginRuntimeStore.h
 * @brief SQLite 插件描述元数据存储
 */

#ifndef DCP_WORKER_PLUGIN_STORE_PLUGIN_RUNTIME_STORE_H
#define DCP_WORKER_PLUGIN_STORE_PLUGIN_RUNTIME_STORE_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace dcp {

/** @brief 可持久化的稳定插件描述 */
struct PluginMetadata
{
    std::string instanceId;
    std::string routeKey;
    std::int64_t pluginId = 0;
    std::string rpcEndpoint;
    std::string pluginVersion;
    std::string metadataDigest;
    std::string modelInfoJson;
    std::vector<std::string> algorithms;
    std::string pluginType;
};

/**
 * @brief 线程安全的 SQLite 元数据 Adapter
 *
 * 数据库行只用于运行态诊断，不表示插件当前在线。实时可用性由 PluginDirectory
 * 租约和 Master 快照目录决定，也不允许该存储打开权威 plugin.db。
 */
class PluginRuntimeStore
{
public:
    PluginRuntimeStore() = default;
    ~PluginRuntimeStore();

    PluginRuntimeStore(const PluginRuntimeStore&) = delete;
    PluginRuntimeStore& operator=(const PluginRuntimeStore&) = delete;

    /** @brief 打开数据库并执行幂等 schema 迁移 */
    bool Open(const std::string& databasePath);

    /** @brief 写入或替换插件描述 */
    bool Upsert(const PluginMetadata& metadata);

    /** @brief 按实例 ID 删除插件描述 */
    bool Remove(const std::string& instanceId);

    /** @brief 列出全部运行态诊断记录；损坏 JSON 会降级为空算法列表 */
    std::vector<PluginMetadata> List() const;

    /** @brief 当前 schema 版本，未打开时返回 0 */
    int SchemaVersion() const;

    /** @brief 最近一次错误信息 */
    std::string LastError() const;

    /** @brief 累计存储失败次数，供运行态指标采集 */
    std::uint64_t FailureCount() const;

private:
    enum class TablePresence
    {
        kAbsent,
        kPresent,
        kError,
    };

    bool ExecuteNoLock(const char* sql);
    TablePresence GetTablePresenceNoLock(const char* tableName) const;
    std::optional<int> SchemaVersionNoLock() const;
    void SetErrorNoLock(const std::string& error) const;
    void CloseNoLock();

    mutable std::mutex m_mutex;
    sqlite3* m_database = nullptr;
    mutable std::string m_lastError;
    mutable std::atomic<std::uint64_t> m_failureCount{0};
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_STORE_PLUGIN_RUNTIME_STORE_H
