/**
 * @file PluginMetadataStore.cpp
 * @brief SQLite 插件描述元数据存储实现
 */

#include "PluginMetadataStore.h"

#include <filesystem>
#include <memory>
#include <utility>

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "Log/Log.h"

namespace dcp {
namespace {

constexpr int kCurrentSchemaVersion = 2;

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

PluginMetadataStore::~PluginMetadataStore()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    CloseNoLock();
}

bool PluginMetadataStore::Open(const std::string& databasePath)
{
    if (databasePath.empty()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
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

    const int existingVersion = SchemaVersionNoLock();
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
    // schema v2：主键由 plugin_id 改为 route_key（硬切，旧缓存表直接重建，运行期由插件注册重填）
    if (existingVersion < kCurrentSchemaVersion && !ExecuteNoLock("DROP TABLE IF EXISTS plugins")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    if (!ExecuteNoLock("CREATE TABLE IF NOT EXISTS plugins ("
                                                            "route_key TEXT PRIMARY KEY,"
                                                            "port INTEGER NOT NULL,"
                                                            "plugin_version TEXT NOT NULL DEFAULT '1.0',"
                                                            "catalog_id INTEGER NOT NULL DEFAULT -1,"
                                                            "model_info_json TEXT NOT NULL DEFAULT '',"
                                                            "algorithms TEXT NOT NULL DEFAULT '[]',"
                                                            "type TEXT NOT NULL DEFAULT '',"
                                                            "updated_at TEXT NOT NULL DEFAULT (datetime('now')))")) {
        ExecuteNoLock("ROLLBACK");
        CloseNoLock();
        return false;
    }
    if (existingVersion < kCurrentSchemaVersion && !ExecuteNoLock("PRAGMA user_version = 2")) {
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
    INFOLOG("插件元数据数据库已初始化: path=%s schema=%d", databasePath.c_str(), kCurrentSchemaVersion);
    return true;
}

bool PluginMetadataStore::Upsert(const PluginMetadata& metadata)
{
    if (metadata.routeKey.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_database == nullptr) {
        return false;
    }

    const char* sql =
        "INSERT OR REPLACE INTO plugins "
        "(route_key, port, plugin_version, catalog_id, model_info_json, algorithms, type, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, datetime('now'))";
    Statement statement(m_database, sql);
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }

    const std::string algorithmsJson = nlohmann::json(metadata.algorithms).dump();
    sqlite3_bind_text(statement.Get(), 1, metadata.routeKey.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement.Get(), 2, metadata.port);
    sqlite3_bind_text(statement.Get(), 3, metadata.pluginVersion.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(statement.Get(), 4, metadata.catalogId);
    sqlite3_bind_text(statement.Get(), 5, metadata.modelInfoJson.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement.Get(), 6, algorithmsJson.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement.Get(), 7, metadata.pluginType.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(statement.Get()) != SQLITE_DONE) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    return true;
}

bool PluginMetadataStore::Remove(const std::string& routeKey)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_database == nullptr) {
        return false;
    }
    Statement statement(m_database, "DELETE FROM plugins WHERE route_key = ?");
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    sqlite3_bind_text(statement.Get(), 1, routeKey.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(statement.Get()) != SQLITE_DONE) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return false;
    }
    return true;
}

std::vector<PluginMetadata> PluginMetadataStore::List() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<PluginMetadata> result;
    if (m_database == nullptr) {
        return result;
    }
    Statement statement(m_database,
                        "SELECT route_key, port, plugin_version, catalog_id, model_info_json, algorithms, type "
                        "FROM plugins ORDER BY route_key");
    if (statement.Get() == nullptr) {
        SetErrorNoLock(sqlite3_errmsg(m_database));
        return result;
    }

    while (sqlite3_step(statement.Get()) == SQLITE_ROW) {
        PluginMetadata metadata;
        metadata.routeKey = ColumnText(statement.Get(), 0);
        metadata.port = sqlite3_column_int(statement.Get(), 1);
        metadata.pluginVersion = ColumnText(statement.Get(), 2);
        metadata.catalogId = sqlite3_column_int(statement.Get(), 3);
        metadata.modelInfoJson = ColumnText(statement.Get(), 4);
        metadata.pluginType = ColumnText(statement.Get(), 6);
        try {
            const auto algorithms = nlohmann::json::parse(ColumnText(statement.Get(), 5));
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
    return result;
}

int PluginMetadataStore::SchemaVersion() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return SchemaVersionNoLock();
}

std::string PluginMetadataStore::LastError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastError;
}

bool PluginMetadataStore::ExecuteNoLock(const char* sql)
{
    char* errorMessage = nullptr;
    if (sqlite3_exec(m_database, sql, nullptr, nullptr, &errorMessage) == SQLITE_OK) {
        return true;
    }
    SetErrorNoLock(errorMessage == nullptr ? sqlite3_errmsg(m_database) : errorMessage);
    sqlite3_free(errorMessage);
    return false;
}

int PluginMetadataStore::SchemaVersionNoLock() const
{
    if (m_database == nullptr) {
        return 0;
    }
    Statement statement(m_database, "PRAGMA user_version");
    if (statement.Get() == nullptr || sqlite3_step(statement.Get()) != SQLITE_ROW) {
        return 0;
    }
    return sqlite3_column_int(statement.Get(), 0);
}

void PluginMetadataStore::SetErrorNoLock(const std::string& error) const
{
    m_lastError = error;
    ERRLOG("插件元数据存储失败: %s", error.c_str());
}

void PluginMetadataStore::CloseNoLock()
{
    if (m_database != nullptr) {
        sqlite3_close(m_database);
        m_database = nullptr;
    }
}

}  // namespace dcp
