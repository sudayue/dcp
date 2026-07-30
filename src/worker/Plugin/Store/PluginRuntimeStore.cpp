/**
 * @file PluginRuntimeStore.cpp
 * @brief SQLite 插件描述元数据存储实现
 */

#include "PluginRuntimeStore.h"

#include <filesystem>
#include <memory>
#include <utility>

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "Log/Log.h"

namespace dcp {
namespace {

constexpr int kCurrentSchemaVersion = 3;

class Statement final
{
public:
    Statement(sqlite3* database, const char* sql)
    {
        if (sqlite3_prepare_v2(database, sql, -1, &m_statement, nullptr) != SQLITE_OK) {
            m_statement = nullptr;
        }
    }

    ~Statement()
    {
        if (m_statement != nullptr) {
            sqlite3_finalize(m_statement);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    sqlite3_stmt* Get() const { return m_statement; }

private:
    sqlite3_stmt* m_statement = nullptr;
};

std::string ColumnText(sqlite3_stmt* statement, int column)
{
    const auto* text = sqlite3_column_text(statement, column);
    return text == nullptr ? std::string{} : reinterpret_cast<const char*>(text);
}

}  // namespace

PluginRuntimeStore::~PluginRuntimeStore()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    CloseNoLock();
}

bool PluginRuntimeStore::Open(const std::string& databasePath)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (databasePath.empty()) {
        SetErrorNoLock("插件数据库路径为空");
        return false;
    }

    CloseNoLock();
    try {
        const std::filesystem::path path(databasePath);
        if (databasePath != ":memory:" && !path.parent_path().empty()) {
            std::filesystem::create_directories(path.parent_path());
        }
    } catch (const std::exception& exception) {
        SetErrorNoLock("无法创建插件数据库目录: " + std::string(exception.what()));
        return false;
    }

    if (sqlite3_open_v2(databasePath.c_str(), &m_database,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        SetErrorNoLock(m_database == nullptr ? "无法打开插件数据库" : sqlite3_errmsg(m_database));
        CloseNoLock();
        return false;
    }
    sqlite3_busy_timeout(m_database, 3000);

    const TablePresence pluginInfoPresence = GetTablePresenceNoLock("plugin_info");
    const TablePresence modelInfoPresence = GetTablePresenceNoLock("model_info");
    if (pluginInfoPresence == TablePresence::kError || modelInfoPresence == TablePresence::kError) {
        CloseNoLock();
        return false;
    }
    if (pluginInfoPresence == TablePresence::kPresent || modelInfoPresence == TablePresence::kPresent) {
        SetErrorNoLock("拒绝将权威 plugin.db 作为 plugin_runtime.db 使用");
        CloseNoLock();
        return false;
    }

    const std::optional<int> existingVersionResult = SchemaVersionNoLock();
    if (!existingVersionResult.has_value()) {
        CloseNoLock();
        return false;
    }
    const int existingVersion = *existingVersionResult;
    if (existingVersion > kCurrentSchemaVersion) {
        SetErrorNoLock("插件数据库 schema 版本高于当前程序");
        CloseNoLock();
        return false;
    }

    if (!ExecuteNoLock("BEGIN IMMEDIATE")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    // 运行数据可由实时注册重建，旧 plugins 表和早期 plugin_runtime 表不执行数据迁移。
    if (existingVersion < kCurrentSchemaVersion &&
        (!ExecuteNoLock("DROP TABLE IF EXISTS plugins") || !ExecuteNoLock("DROP TABLE IF EXISTS plugin_runtime"))) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    if (!ExecuteNoLock("CREATE TABLE IF NOT EXISTS plugin_runtime ("
                       "instance_id TEXT PRIMARY KEY,"
                       "route_key TEXT NOT NULL,"
                       "plugin_id INTEGER NOT NULL DEFAULT 0,"
                       "rpc_endpoint TEXT NOT NULL,"
                       "plugin_version TEXT NOT NULL DEFAULT '',"
                       "metadata_digest TEXT NOT NULL DEFAULT '',"
                       "model_info_json TEXT NOT NULL DEFAULT '',"
                       "algorithms_json TEXT NOT NULL DEFAULT '[]',"
                       "plugin_type TEXT NOT NULL DEFAULT '',"
                       "updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP)")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    if (!ExecuteNoLock("CREATE INDEX IF NOT EXISTS idx_plugin_runtime_route_key ON plugin_runtime(route_key)")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    if (existingVersion < kCurrentSchemaVersion && !ExecuteNoLock("PRAGMA user_version = 3")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    if (!ExecuteNoLock("COMMIT")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }

    m_lastError.clear();
    INFOLOG("插件运行数据库已初始化: path=%s schema=%d", databasePath.c_str(), kCurrentSchemaVersion);
    return true;
}

bool PluginRuntimeStore::Upsert(const PluginMetadata& metadata)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (metadata.instanceId.empty() || metadata.routeKey.empty() || metadata.rpcEndpoint.empty()) {
        SetErrorNoLock("插件元数据缺少 instance_id、route_key 或 rpc_endpoint");
        return false;
    }
    if (m_database == nullptr) {
        SetErrorNoLock("插件运行数据库尚未打开，无法写入");
        return false;
    }

    const char* sql =
        "INSERT INTO plugin_runtime "
        "(instance_id, route_key, plugin_id, rpc_endpoint, plugin_version, metadata_digest, "
        "model_info_json, algorithms_json, plugin_type, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP) "
        "ON CONFLICT(instance_id) DO UPDATE SET route_key=excluded.route_key, "
        "plugin_id=excluded.plugin_id, rpc_endpoint=excluded.rpc_endpoint, "
        "plugin_version=excluded.plugin_version, metadata_digest=excluded.metadata_digest, "
        "model_info_json=excluded.model_info_json, algorithms_json=excluded.algorithms_json, "
        "plugin_type=excluded.plugin_type, updated_at=CURRENT_TIMESTAMP";
    Statement statement(m_database, sql);
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }

    const std::string algorithmsJson = nlohmann::json(metadata.algorithms).dump();
    const bool bindSucceeded =
        sqlite3_bind_text(statement.Get(), 1, metadata.instanceId.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 2, metadata.routeKey.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_int64(statement.Get(), 3, metadata.pluginId) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 4, metadata.rpcEndpoint.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 5, metadata.pluginVersion.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 6, metadata.metadataDigest.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 7, metadata.modelInfoJson.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 8, algorithmsJson.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(statement.Get(), 9, metadata.pluginType.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
    if (!bindSucceeded) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    if (sqlite3_step(statement.Get()) != SQLITE_DONE) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    return true;
}

bool PluginRuntimeStore::Remove(const std::string& instanceId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (instanceId.empty()) {
        SetErrorNoLock("删除插件元数据时 instance_id 为空");
        return false;
    }
    if (m_database == nullptr) {
        SetErrorNoLock("插件运行数据库尚未打开，无法删除");
        return false;
    }
    Statement statement(m_database, "DELETE FROM plugin_runtime WHERE instance_id = ?");
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    if (sqlite3_bind_text(statement.Get(), 1, instanceId.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    if (sqlite3_step(statement.Get()) != SQLITE_DONE) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    return true;
}

std::vector<PluginMetadata> PluginRuntimeStore::List() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<PluginMetadata> result;
    if (m_database == nullptr) {
        return result;
    }
    Statement statement(
        m_database,
        "SELECT instance_id, route_key, plugin_id, rpc_endpoint, plugin_version, metadata_digest, model_info_json, "
        "algorithms_json, plugin_type FROM plugin_runtime ORDER BY route_key, instance_id");
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return result;
    }

    int stepResult = SQLITE_ROW;
    while ((stepResult = sqlite3_step(statement.Get())) == SQLITE_ROW) {
        PluginMetadata metadata;
        metadata.instanceId = ColumnText(statement.Get(), 0);
        metadata.routeKey = ColumnText(statement.Get(), 1);
        metadata.pluginId = sqlite3_column_int64(statement.Get(), 2);
        metadata.rpcEndpoint = ColumnText(statement.Get(), 3);
        metadata.pluginVersion = ColumnText(statement.Get(), 4);
        metadata.metadataDigest = ColumnText(statement.Get(), 5);
        metadata.modelInfoJson = ColumnText(statement.Get(), 6);
        metadata.pluginType = ColumnText(statement.Get(), 8);
        try {
            const auto algorithms = nlohmann::json::parse(ColumnText(statement.Get(), 7));
            if (algorithms.is_array()) {
                for (const auto& algorithm : algorithms) {
                    if (algorithm.is_string()) {
                        metadata.algorithms.push_back(algorithm.get<std::string>());
                    }
                }
            }
        } catch (const nlohmann::json::exception& exception) {
            WARNLOG("插件算法元数据 JSON 损坏，已降级为空列表: route_key=%s error=%s", metadata.routeKey.c_str(),
                    exception.what());
        }
        result.push_back(std::move(metadata));
    }
    if (stepResult != SQLITE_DONE) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
    }
    return result;
}

int PluginRuntimeStore::SchemaVersion() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return SchemaVersionNoLock().value_or(0);
}

std::string PluginRuntimeStore::LastError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastError;
}

std::uint64_t PluginRuntimeStore::FailureCount() const
{
    return m_failureCount.load(std::memory_order_relaxed);
}

bool PluginRuntimeStore::ExecuteNoLock(const char* sql)
{
    char* errorMessage = nullptr;
    if (sqlite3_exec(m_database, sql, nullptr, nullptr, &errorMessage) == SQLITE_OK) {
        return true;
    }
    SetErrorNoLock(errorMessage == nullptr ? sqlite3_errmsg(m_database) : errorMessage);
    sqlite3_free(errorMessage);
    return false;
}

PluginRuntimeStore::TablePresence PluginRuntimeStore::GetTablePresenceNoLock(const char* tableName) const
{
    Statement statement(m_database, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=? LIMIT 1");
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return TablePresence::kError;
    }
    if (sqlite3_bind_text(statement.Get(), 1, tableName, -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return TablePresence::kError;
    }
    const int stepResult = sqlite3_step(statement.Get());
    if (stepResult == SQLITE_ROW) {
        return TablePresence::kPresent;
    }
    if (stepResult == SQLITE_DONE) {
        return TablePresence::kAbsent;
    }
    SetErrorNoLock(sqlite3_errmsg(m_database));
    return TablePresence::kError;
}

std::optional<int> PluginRuntimeStore::SchemaVersionNoLock() const
{
    if (m_database == nullptr) {
        return 0;
    }
    Statement statement(m_database, "PRAGMA user_version");
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return std::nullopt;
    }
    if (sqlite3_step(statement.Get()) != SQLITE_ROW) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return std::nullopt;
    }
    return sqlite3_column_int(statement.Get(), 0);
}

void PluginRuntimeStore::SetErrorNoLock(const std::string& error) const
{
    m_lastError = error;
    m_failureCount.fetch_add(1, std::memory_order_relaxed);
    ERRLOG("插件元数据存储失败: %s", error.c_str());
}

void PluginRuntimeStore::CloseNoLock()
{
    if (m_database != nullptr) {
        sqlite3_close(m_database);
        m_database = nullptr;
    }
}

}  // namespace dcp
