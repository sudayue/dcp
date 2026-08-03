/**
 * @file RuntimeDb.cpp
 * @brief Master/Standalone 本机只写运维投影实现
 */

#include "RuntimeDb.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <utility>

#include <sqlite3.h>

#include "Log/Log.h"

namespace dcp {
namespace {

constexpr const char* kSchemaSql = R"(
PRAGMA user_version = 2;
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    owner_pid INTEGER NOT NULL CHECK (owner_pid > 0),
    mode TEXT NOT NULL CHECK (mode IN ('master', 'standalone')),
    ready INTEGER NOT NULL CHECK (ready IN (0, 1))
);

CREATE TABLE IF NOT EXISTS worker_runtime (
    worker_endpoint TEXT PRIMARY KEY,
    worker_instance_id TEXT NOT NULL,
    projection_sequence INTEGER NOT NULL CHECK (projection_sequence > 0),
    status TEXT NOT NULL CHECK (status IN ('ONLINE', 'OFFLINE')),
    active_tasks INTEGER NOT NULL CHECK (active_tasks >= 0),
    max_tasks INTEGER NOT NULL CHECK (max_tasks >= 0)
);

CREATE TABLE IF NOT EXISTS plugin_runtime (
    instance_id TEXT PRIMARY KEY,
    plugin_id INTEGER NOT NULL CHECK (plugin_id > 0),
    process_id INTEGER NOT NULL CHECK (process_id > 0),
    projection_sequence INTEGER NOT NULL CHECK (projection_sequence > 0),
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

struct StatementDeleter
{
    void operator()(sqlite3_stmt* statement) const noexcept
    {
        if (statement != nullptr) {
            sqlite3_finalize(statement);
        }
    }
};

using Statement = std::unique_ptr<sqlite3_stmt, StatementDeleter>;

Statement Prepare(sqlite3* db, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) != SQLITE_OK) {
        return {};
    }
    return Statement(statement);
}

bool BindText(sqlite3_stmt* statement, int index, const std::string& value)
{
    return sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

bool RemoveProjectionFile(const std::filesystem::path& path)
{
    std::error_code error;
    std::filesystem::remove(path, error);
    if (error) {
        WARNLOG("RuntimeDb 删除旧文件失败：path=%s error=%s", path.c_str(), error.message().c_str());
        return false;
    }
    return true;
}

}  // namespace

RuntimeDb::RuntimeDb(RuntimeDbOptions options) : m_options(std::move(options)) {}

RuntimeDb::~RuntimeDb()
{
    Close();
}

bool RuntimeDb::Initialize(int ownerPid)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    CloseLocked();

    if (ownerPid <= 0 || m_options.dbPath.empty() ||
        (m_options.mode != "master" && m_options.mode != "standalone")) {
        WARNLOG("RuntimeDb 初始化参数无效");
        return false;
    }

    if (!RemoveProjectionFile(m_options.dbPath) ||
        !RemoveProjectionFile(m_options.dbPath.string() + "-wal") ||
        !RemoveProjectionFile(m_options.dbPath.string() + "-shm")) {
        return false;
    }

    const auto parent = m_options.dbPath.parent_path();
    if (!parent.empty()) {
        std::error_code errorCode;
        std::filesystem::create_directories(parent, errorCode);
        if (errorCode) {
            WARNLOG("RuntimeDb 创建目录失败：%s", errorCode.message().c_str());
            return false;
        }
    }

    const int openResult = sqlite3_open_v2(m_options.dbPath.c_str(), &m_db,
                                           SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (openResult != SQLITE_OK) {
        WARNLOG("RuntimeDb 打开失败：%s", m_db != nullptr ? sqlite3_errmsg(m_db) : "未知错误");
        CloseLocked();
        return false;
    }
    sqlite3_busy_timeout(m_db, 100);

    if (!CreateSchemaLocked()) {
        CloseLocked();
        return false;
    }

    constexpr const char* kMetaSql =
        "INSERT OR REPLACE INTO runtime_meta(singleton, owner_pid, mode, ready) VALUES(1, ?, ?, 0)";
    Statement statement = Prepare(m_db, kMetaSql);
    if (!statement || sqlite3_bind_int(statement.get(), 1, ownerPid) != SQLITE_OK ||
        !BindText(statement.get(), 2, m_options.mode) || sqlite3_step(statement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 写入进程元数据失败：%s", sqlite3_errmsg(m_db));
        CloseLocked();
        return false;
    }

    m_available = true;
    INFOLOG("RuntimeDb 已初始化：%s", m_options.dbPath.c_str());
    return true;
}

bool RuntimeDb::SetReady(bool ready)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_available || m_db == nullptr) {
        return false;
    }

    Statement statement = Prepare(m_db, "UPDATE runtime_meta SET ready = ? WHERE singleton = 1");
    if (!statement || sqlite3_bind_int(statement.get(), 1, ready ? 1 : 0) != SQLITE_OK ||
        sqlite3_step(statement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 更新 ready 失败：%s", sqlite3_errmsg(m_db));
        MarkUnavailableLocked();
        return false;
    }
    return true;
}

bool RuntimeDb::ProjectWorker(const WorkerRuntimeRow& worker)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_available || m_db == nullptr || worker.endpoint.empty() || worker.instanceId.empty() ||
        worker.sequence == 0) {
        return false;
    }
    if (!BeginLocked()) {
        return false;
    }

    constexpr const char* kWorkerSql =
        "INSERT INTO worker_runtime(worker_endpoint, worker_instance_id, projection_sequence, "
        "status, active_tasks, max_tasks) "
        "VALUES(?, ?, ?, 'OFFLINE', 0, 0) "
        "ON CONFLICT(worker_endpoint) DO UPDATE SET "
        "worker_instance_id=excluded.worker_instance_id, "
        "projection_sequence=excluded.projection_sequence, "
        "status='OFFLINE', active_tasks=0, max_tasks=0 "
        "WHERE excluded.projection_sequence > worker_runtime.projection_sequence";
    Statement workerStatement = Prepare(m_db, kWorkerSql);
    if (!workerStatement || !BindText(workerStatement.get(), 1, worker.endpoint) ||
        !BindText(workerStatement.get(), 2, worker.instanceId) ||
        sqlite3_bind_int64(workerStatement.get(), 3, static_cast<sqlite3_int64>(worker.sequence)) != SQLITE_OK ||
        sqlite3_step(workerStatement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 投影 Worker 注册失败：%s", sqlite3_errmsg(m_db));
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }

    if (sqlite3_changes(m_db) == 0) {
        return CommitLocked();
    }

    Statement plugins = Prepare(m_db, "UPDATE plugin_runtime SET status='UNKNOWN' WHERE worker_endpoint=?");
    if (!plugins || !BindText(plugins.get(), 1, worker.endpoint) || sqlite3_step(plugins.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 更新旧 Plugin 状态失败：%s", sqlite3_errmsg(m_db));
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }

    return CommitLocked();
}

bool RuntimeDb::ProjectSnapshot(const WorkerRuntimeRow& worker, const std::vector<PluginRuntimeRow>& plugins)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_available || m_db == nullptr || worker.endpoint.empty() || worker.instanceId.empty() ||
        worker.sequence == 0 || worker.maxTasks == 0 || worker.activeTasks > worker.maxTasks) {
        return false;
    }
    if (!BeginLocked()) {
        return false;
    }

    constexpr const char* kWorkerSql =
        "INSERT INTO worker_runtime(worker_endpoint, worker_instance_id, projection_sequence, "
        "status, active_tasks, max_tasks) "
        "VALUES(?, ?, ?, 'ONLINE', ?, ?) "
        "ON CONFLICT(worker_endpoint) DO UPDATE SET "
        "worker_instance_id=excluded.worker_instance_id, "
        "projection_sequence=excluded.projection_sequence, "
        "status='ONLINE', active_tasks=excluded.active_tasks, max_tasks=excluded.max_tasks "
        "WHERE excluded.projection_sequence > worker_runtime.projection_sequence";
    Statement workerStatement = Prepare(m_db, kWorkerSql);
    if (!workerStatement || !BindText(workerStatement.get(), 1, worker.endpoint) ||
        !BindText(workerStatement.get(), 2, worker.instanceId) ||
        sqlite3_bind_int64(workerStatement.get(), 3, static_cast<sqlite3_int64>(worker.sequence)) != SQLITE_OK ||
        sqlite3_bind_int64(workerStatement.get(), 4, static_cast<sqlite3_int64>(worker.activeTasks)) != SQLITE_OK ||
        sqlite3_bind_int64(workerStatement.get(), 5, static_cast<sqlite3_int64>(worker.maxTasks)) != SQLITE_OK ||
        sqlite3_step(workerStatement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 投影 Worker 快照失败：%s", sqlite3_errmsg(m_db));
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }

    if (sqlite3_changes(m_db) == 0) {
        return CommitLocked();
    }

    Statement removeOld = Prepare(m_db, "DELETE FROM plugin_runtime WHERE worker_endpoint=?");
    if (!removeOld || !BindText(removeOld.get(), 1, worker.endpoint) ||
        sqlite3_step(removeOld.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 删除旧 Plugin 投影失败：%s", sqlite3_errmsg(m_db));
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }

    constexpr const char* kPluginSql =
        "INSERT INTO plugin_runtime(instance_id, plugin_id, process_id, projection_sequence, "
        "status, worker_endpoint, rpc_endpoint) "
        "VALUES(?, ?, ?, ?, 'RUNNING', ?, ?) "
        "ON CONFLICT(instance_id) DO UPDATE SET "
        "plugin_id=excluded.plugin_id, process_id=excluded.process_id, "
        "projection_sequence=excluded.projection_sequence, status='RUNNING', "
        "worker_endpoint=excluded.worker_endpoint, rpc_endpoint=excluded.rpc_endpoint "
        "WHERE excluded.projection_sequence > plugin_runtime.projection_sequence";
    for (const auto& plugin : plugins) {
        if (plugin.instanceId.empty() || plugin.pluginId <= 0 || plugin.processId <= 0 || plugin.rpcEndpoint.empty()) {
            WARNLOG("RuntimeDb 收到无效 Plugin 投影");
            RollbackLocked();
            MarkUnavailableLocked();
            return false;
        }

        Statement pluginStatement = Prepare(m_db, kPluginSql);
        if (!pluginStatement || !BindText(pluginStatement.get(), 1, plugin.instanceId) ||
            sqlite3_bind_int64(pluginStatement.get(), 2, plugin.pluginId) != SQLITE_OK ||
            sqlite3_bind_int64(pluginStatement.get(), 3, plugin.processId) != SQLITE_OK ||
            sqlite3_bind_int64(pluginStatement.get(), 4, static_cast<sqlite3_int64>(worker.sequence)) != SQLITE_OK ||
            !BindText(pluginStatement.get(), 5, worker.endpoint) ||
            !BindText(pluginStatement.get(), 6, plugin.rpcEndpoint) ||
            sqlite3_step(pluginStatement.get()) != SQLITE_DONE) {
            WARNLOG("RuntimeDb 插入 Plugin 投影失败：%s", sqlite3_errmsg(m_db));
            RollbackLocked();
            MarkUnavailableLocked();
            return false;
        }
    }

    return CommitLocked();
}

bool RuntimeDb::ProjectOffline(const WorkerRuntimeRow& worker)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_available || m_db == nullptr || worker.endpoint.empty() || worker.instanceId.empty() ||
        worker.sequence == 0) {
        return false;
    }
    if (!BeginLocked()) {
        return false;
    }

    constexpr const char* kWorkerSql =
        "INSERT INTO worker_runtime(worker_endpoint, worker_instance_id, projection_sequence, "
        "status, active_tasks, max_tasks) "
        "VALUES(?, ?, ?, 'OFFLINE', 0, 0) "
        "ON CONFLICT(worker_endpoint) DO UPDATE SET "
        "worker_instance_id=excluded.worker_instance_id, "
        "projection_sequence=excluded.projection_sequence, "
        "status='OFFLINE', active_tasks=0, max_tasks=0 "
        "WHERE excluded.projection_sequence > worker_runtime.projection_sequence";
    Statement workerStatement = Prepare(m_db, kWorkerSql);
    if (!workerStatement || !BindText(workerStatement.get(), 1, worker.endpoint) ||
        !BindText(workerStatement.get(), 2, worker.instanceId) ||
        sqlite3_bind_int64(workerStatement.get(), 3, static_cast<sqlite3_int64>(worker.sequence)) != SQLITE_OK ||
        sqlite3_step(workerStatement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 投影 Worker 离线失败：%s", sqlite3_errmsg(m_db));
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }

    if (sqlite3_changes(m_db) == 0) {
        return CommitLocked();
    }

    Statement plugins = Prepare(m_db, "UPDATE plugin_runtime SET status='UNKNOWN' WHERE worker_endpoint=?");
    if (!plugins || !BindText(plugins.get(), 1, worker.endpoint) || sqlite3_step(plugins.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 投影 Plugin 离线失败：%s", sqlite3_errmsg(m_db));
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }

    return CommitLocked();
}

void RuntimeDb::Close()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    CloseLocked();
}

bool RuntimeDb::IsAvailable() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_available;
}

bool RuntimeDb::CreateSchemaLocked()
{
    if (!ExecuteLocked(kSchemaSql)) {
        WARNLOG("RuntimeDb 创建 Schema 失败：%s", m_db != nullptr ? sqlite3_errmsg(m_db) : "未知错误");
        return false;
    }
    return true;
}

bool RuntimeDb::ExecuteLocked(const char* sql)
{
    char* errorMessage = nullptr;
    const int result = sqlite3_exec(m_db, sql, nullptr, nullptr, &errorMessage);
    if (result != SQLITE_OK) {
        WARNLOG("RuntimeDb SQL 执行失败：%s", errorMessage != nullptr ? errorMessage : "未知错误");
        sqlite3_free(errorMessage);
        return false;
    }
    return true;
}

bool RuntimeDb::BeginLocked()
{
    if (ExecuteLocked("BEGIN IMMEDIATE")) {
        return true;
    }
    MarkUnavailableLocked();
    return false;
}

bool RuntimeDb::CommitLocked()
{
    if (ExecuteLocked("COMMIT")) {
        return true;
    }
    RollbackLocked();
    MarkUnavailableLocked();
    return false;
}

void RuntimeDb::RollbackLocked()
{
    if (m_db != nullptr) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
}

void RuntimeDb::MarkUnavailableLocked()
{
    m_available = false;
}

void RuntimeDb::CloseLocked()
{
    if (m_db != nullptr) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
    m_available = false;
}

}  // namespace dcp
