/**
 * @file RuntimeDb.cpp
 * @brief Master 运行时只读运维投影数据库实现
 */

#include "RuntimeDb.h"

#include <cstdio>
#include <filesystem>

#include <sqlite3.h>

#include "Log/Log.h"

namespace dcp {

namespace {

constexpr const char* kSchemaSql = R"(
PRAGMA user_version = 1;
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    owner_pid INTEGER NOT NULL CHECK (owner_pid > 0),
    mode TEXT NOT NULL CHECK (mode IN ('master', 'standalone')),
    ready INTEGER NOT NULL CHECK (ready IN (0, 1))
);

CREATE TABLE IF NOT EXISTS worker_runtime (
    worker_endpoint TEXT PRIMARY KEY,
    status TEXT NOT NULL CHECK (status IN ('ONLINE', 'OFFLINE')),
    active_tasks INTEGER NOT NULL CHECK (active_tasks >= 0),
    max_tasks INTEGER NOT NULL CHECK (max_tasks >= 0)
);

CREATE TABLE IF NOT EXISTS plugin_runtime (
    instance_id TEXT PRIMARY KEY,
    plugin_id INTEGER NOT NULL CHECK (plugin_id > 0),
    process_id INTEGER NOT NULL CHECK (process_id > 0),
    status TEXT NOT NULL CHECK (status IN ('RUNNING', 'UNKNOWN')),
    worker_endpoint TEXT NOT NULL,
    rpc_endpoint TEXT NOT NULL,
    UNIQUE (rpc_endpoint),
    FOREIGN KEY (worker_endpoint)
        REFERENCES worker_runtime(worker_endpoint)
        ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS plugin_runtime_plugin_id
    ON plugin_runtime(plugin_id);

CREATE INDEX IF NOT EXISTS plugin_runtime_worker
    ON plugin_runtime(worker_endpoint);
)";

}  // namespace

RuntimeDb::RuntimeDb(RuntimeDbOptions options) : m_options(std::move(options)) {}

RuntimeDb::~RuntimeDb()
{
    Close();
}

bool RuntimeDb::Initialize(int ownerPid)
{
    Close();

    // 删除旧文件并重建
    std::error_code errorCode;
    std::filesystem::remove(m_options.dbPath, errorCode);
    if (errorCode) {
        WARNLOG("RuntimeDb 删除旧文件失败：%s", errorCode.message().c_str());
    }

    // 确保父目录存在
    const auto parentDir = m_options.dbPath.parent_path();
    if (!parentDir.empty()) {
        std::filesystem::create_directories(parentDir, errorCode);
        if (errorCode) {
            WARNLOG("RuntimeDb 创建目录失败：%s", errorCode.message().c_str());
        }
    }

    const int openResult = sqlite3_open(m_options.dbPath.c_str(), &m_db);
    if (openResult != SQLITE_OK) {
        WARNLOG("RuntimeDb 打开数据库失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }

    if (!CreateSchema()) {
        MarkUnavailable();
        return false;
    }

    // 写入 runtime_meta
    const std::string metaSql =
        "INSERT OR REPLACE INTO runtime_meta (singleton, owner_pid, mode, ready) VALUES (1, ?, ?, 1)";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, metaSql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 准备 meta 语句失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }
    sqlite3_bind_int(stmt, 1, ownerPid);
    sqlite3_bind_text(stmt, 2, m_options.mode.c_str(), -1, SQLITE_TRANSIENT);
    const int stepResult = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (stepResult != SQLITE_DONE) {
        WARNLOG("RuntimeDb 写入 meta 失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }

    m_available = true;
    INFOLOG("RuntimeDb 初始化成功：%s", m_options.dbPath.c_str());
    return true;
}

void RuntimeDb::Close()
{
    if (m_db != nullptr) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
    m_available = false;
}

bool RuntimeDb::IsAvailable() const
{
    return m_available;
}

bool RuntimeDb::UpsertWorkerSnapshot(const WorkerRuntimeRow& worker, const std::vector<PluginRuntimeRow>& plugins)
{
    if (!m_available || m_db == nullptr) {
        return false;
    }

    // 单事务：UPSERT Worker + DELETE 旧 Plugin + INSERT 新 Plugin
    if (sqlite3_exec(m_db, "BEGIN TRANSACTION", nullptr, nullptr, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 开始事务失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }

    const auto rollback = [this]() {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        MarkUnavailable();
    };

    // UPSERT Worker
    const std::string upsertSql = "INSERT INTO worker_runtime (worker_endpoint, status, active_tasks, max_tasks) "
                                  "VALUES (?, 'ONLINE', ?, ?) "
                                  "ON CONFLICT(worker_endpoint) DO UPDATE SET "
                                  "status = 'ONLINE', active_tasks = excluded.active_tasks, "
                                  "max_tasks = excluded.max_tasks";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, upsertSql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 准备 UPSERT 语句失败：%s", sqlite3_errmsg(m_db));
        rollback();
        return false;
    }
    sqlite3_bind_text(stmt, 1, worker.workerEndpoint.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, worker.activeTasks);
    sqlite3_bind_int(stmt, 3, worker.maxTasks);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        WARNLOG("RuntimeDb UPSERT Worker 失败：%s", sqlite3_errmsg(m_db));
        sqlite3_finalize(stmt);
        rollback();
        return false;
    }
    sqlite3_finalize(stmt);

    // DELETE 该 Worker 的旧 Plugin 行
    const std::string deleteSql = "DELETE FROM plugin_runtime WHERE worker_endpoint = ?";
    if (sqlite3_prepare_v2(m_db, deleteSql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 准备 DELETE 语句失败：%s", sqlite3_errmsg(m_db));
        rollback();
        return false;
    }
    sqlite3_bind_text(stmt, 1, worker.workerEndpoint.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        WARNLOG("RuntimeDb DELETE Plugin 失败：%s", sqlite3_errmsg(m_db));
        sqlite3_finalize(stmt);
        rollback();
        return false;
    }
    sqlite3_finalize(stmt);

    // INSERT 当前全部 Plugin 行
    const std::string insertSql = "INSERT INTO plugin_runtime "
                                  "(instance_id, plugin_id, process_id, status, worker_endpoint, rpc_endpoint) "
                                  "VALUES (?, ?, ?, 'RUNNING', ?, ?)";
    for (const auto& plugin : plugins) {
        if (sqlite3_prepare_v2(m_db, insertSql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            WARNLOG("RuntimeDb 准备 INSERT Plugin 语句失败：%s", sqlite3_errmsg(m_db));
            rollback();
            return false;
        }
        sqlite3_bind_text(stmt, 1, plugin.instanceId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, plugin.pluginId);
        sqlite3_bind_int64(stmt, 3, plugin.processId);
        sqlite3_bind_text(stmt, 4, plugin.workerEndpoint.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, plugin.rpcEndpoint.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            WARNLOG("RuntimeDb INSERT Plugin 失败：%s", sqlite3_errmsg(m_db));
            sqlite3_finalize(stmt);
            rollback();
            return false;
        }
        sqlite3_finalize(stmt);
    }

    if (sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 提交事务失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }
    return true;
}

bool RuntimeDb::MarkWorkerOffline(const std::string& workerEndpoint)
{
    if (!m_available || m_db == nullptr) {
        return false;
    }

    if (sqlite3_exec(m_db, "BEGIN TRANSACTION", nullptr, nullptr, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 开始事务失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }

    const auto rollback = [this]() {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        MarkUnavailable();
    };

    // Worker → OFFLINE
    const std::string updateWorkerSql = "UPDATE worker_runtime SET status = 'OFFLINE' WHERE worker_endpoint = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, updateWorkerSql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 准备 UPDATE Worker 语句失败：%s", sqlite3_errmsg(m_db));
        rollback();
        return false;
    }
    sqlite3_bind_text(stmt, 1, workerEndpoint.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        WARNLOG("RuntimeDb UPDATE Worker OFFLINE 失败：%s", sqlite3_errmsg(m_db));
        sqlite3_finalize(stmt);
        rollback();
        return false;
    }
    sqlite3_finalize(stmt);

    // 该 Worker Plugin → UNKNOWN
    const std::string updatePluginSql = "UPDATE plugin_runtime SET status = 'UNKNOWN' WHERE worker_endpoint = ?";
    if (sqlite3_prepare_v2(m_db, updatePluginSql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 准备 UPDATE Plugin 语句失败：%s", sqlite3_errmsg(m_db));
        rollback();
        return false;
    }
    sqlite3_bind_text(stmt, 1, workerEndpoint.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        WARNLOG("RuntimeDb UPDATE Plugin UNKNOWN 失败：%s", sqlite3_errmsg(m_db));
        sqlite3_finalize(stmt);
        rollback();
        return false;
    }
    sqlite3_finalize(stmt);

    if (sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        WARNLOG("RuntimeDb 提交事务失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailable();
        return false;
    }
    return true;
}

std::vector<WorkerRuntimeRow> RuntimeDb::QueryWorkers() const
{
    std::vector<WorkerRuntimeRow> rows;
    if (!m_available || m_db == nullptr) {
        return rows;
    }

    const std::string querySql = "SELECT worker_endpoint, status, active_tasks, max_tasks FROM worker_runtime";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, querySql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return rows;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        WorkerRuntimeRow row;
        row.workerEndpoint = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        row.status = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        row.activeTasks = sqlite3_column_int(stmt, 2);
        row.maxTasks = sqlite3_column_int(stmt, 3);
        rows.push_back(std::move(row));
    }
    sqlite3_finalize(stmt);
    return rows;
}

std::vector<PluginRuntimeRow> RuntimeDb::QueryPlugins(const std::string& workerEndpoint) const
{
    std::vector<PluginRuntimeRow> rows;
    if (!m_available || m_db == nullptr) {
        return rows;
    }

    const std::string querySql =
        "SELECT instance_id, plugin_id, process_id, status, worker_endpoint, rpc_endpoint "
        "FROM plugin_runtime WHERE worker_endpoint = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, querySql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return rows;
    }
    sqlite3_bind_text(stmt, 1, workerEndpoint.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        PluginRuntimeRow row;
        row.instanceId = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        row.pluginId = sqlite3_column_int64(stmt, 1);
        row.processId = sqlite3_column_int64(stmt, 2);
        row.status = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3));
        row.workerEndpoint = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
        row.rpcEndpoint = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5));
        rows.push_back(std::move(row));
    }
    sqlite3_finalize(stmt);
    return rows;
}

bool RuntimeDb::CreateSchema()
{
    char* errorMessage = nullptr;
    const int execResult = sqlite3_exec(m_db, kSchemaSql, nullptr, nullptr, &errorMessage);
    if (execResult != SQLITE_OK) {
        WARNLOG("RuntimeDb 创建 Schema 失败：%s", errorMessage != nullptr ? errorMessage : "未知错误");
        sqlite3_free(errorMessage);
        return false;
    }
    return true;
}

void RuntimeDb::MarkUnavailable()
{
    m_available = false;
}

}  // namespace dcp
