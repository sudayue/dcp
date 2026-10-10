/**
 * @file RuntimeDb.cpp
 * @brief schema6节点、插件实例与操作能力单向投影，不参与路由
 */

#include "RuntimeDb.h"

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <sys/file.h>
#include <unistd.h>

#include "infra/log/Log.h"
#include "node/NodeDirectory.h"
#include "platform/node/PluginPublication.h"

namespace dcp {
namespace {

constexpr const char* kSchemaSql = R"(
PRAGMA user_version = 6;
PRAGMA foreign_keys = ON;
-- WAL 模式：本进程单写 + dcpctl 等外部工具只读，读写不再互斥，
-- 避免外部慢查询阻塞写入触发 BUSY 永久降级
PRAGMA journal_mode = WAL;

CREATE TABLE IF NOT EXISTS runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    owner_pid INTEGER NOT NULL CHECK (owner_pid > 0),
    mode TEXT NOT NULL CHECK (mode IN ('master', 'standalone', 'platform')),
    ready INTEGER NOT NULL CHECK (ready IN (0, 1)),
    projection_kind TEXT NOT NULL DEFAULT 'dcp.platform.runtime.v6' CHECK (projection_kind='dcp.platform.runtime.v6')
);

CREATE TABLE IF NOT EXISTS worker_runtime (
    worker_endpoint TEXT PRIMARY KEY,
    worker_instance_id TEXT NOT NULL,
    projection_sequence INTEGER NOT NULL CHECK (projection_sequence > 0),
    status TEXT NOT NULL CHECK (status IN ('ONLINE', 'OFFLINE'))
);

CREATE TABLE IF NOT EXISTS plugin_runtime (
    worker_endpoint TEXT NOT NULL REFERENCES worker_runtime(worker_endpoint) ON DELETE CASCADE,
    plugin_id TEXT NOT NULL,
    version TEXT NOT NULL,
    package_digest TEXT NOT NULL,
    plugin_instance_id TEXT NOT NULL,
    plugin_endpoint TEXT NOT NULL,
    instance_name TEXT NOT NULL,
    display_name TEXT NOT NULL,
    source TEXT NOT NULL CHECK (source IN ('builtin', 'external')),
    adapter TEXT NOT NULL,
    operations_json TEXT NOT NULL,
    enabled_operations_json TEXT NOT NULL,
    max_live_sessions INTEGER NOT NULL CHECK (max_live_sessions > 0),
    max_running INTEGER NOT NULL CHECK (max_running > 0),
    max_queued INTEGER NOT NULL CHECK (max_queued >= 0),
    max_queued_bytes INTEGER NOT NULL CHECK (max_queued_bytes >= 0),
    max_input_bytes INTEGER NOT NULL CHECK (max_input_bytes > 0),
    max_result_bytes INTEGER NOT NULL CHECK (max_result_bytes > 0),
    PRIMARY KEY(worker_endpoint, plugin_instance_id),
    UNIQUE(plugin_instance_id)
);
CREATE TABLE IF NOT EXISTS operation_runtime (
    plugin_instance_id TEXT NOT NULL REFERENCES plugin_runtime(plugin_instance_id) ON DELETE CASCADE,
    operation TEXT NOT NULL,
    kind TEXT NOT NULL CHECK(kind IN ('Workflow','Compute')),
    visibility TEXT NOT NULL CHECK(visibility IN ('Public','Internal')),
    input_schema TEXT NOT NULL,
    input_version INTEGER NOT NULL,
    input_encoding TEXT NOT NULL,
    output_schema TEXT NOT NULL,
    output_version INTEGER NOT NULL,
    output_encoding TEXT NOT NULL,
    enabled INTEGER NOT NULL CHECK(enabled IN (0,1)),
    max_input_bytes INTEGER NOT NULL CHECK(max_input_bytes >= 0),
    max_result_bytes INTEGER NOT NULL CHECK(max_result_bytes >= 0),
    PRIMARY KEY(plugin_instance_id, operation)
);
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

/// BUSY/LOCKED 属于瞬态锁争用：回滚后允许下次投影重试，不永久降级投影模块
bool IsBusyCode(int resultCode)
{
    const int primary = resultCode & 0xFF;
    return primary == SQLITE_BUSY || primary == SQLITE_LOCKED;
}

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
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    return sqlite3_bind_text(statement, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT) ==
           SQLITE_OK;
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

bool CanReplaceProjection(const std::filesystem::path& path)
{
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return !error;
    }
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(path.c_str(), &database, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (database) {
            sqlite3_close(database);
        }
        return false;
    }
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> owned(database, &sqlite3_close);
    auto version = Prepare(database, "PRAGMA user_version");
    if (!version || sqlite3_step(version.get()) != SQLITE_ROW || sqlite3_column_int(version.get(), 0) != 6) {
        return false;
    }
    auto marker = Prepare(database, "SELECT projection_kind FROM runtime_meta WHERE singleton=1");
    if (!marker || sqlite3_step(marker.get()) != SQLITE_ROW) {
        return false;
    }
    const auto* text = sqlite3_column_text(marker.get(), 0);
    return text && std::string(reinterpret_cast<const char*>(text)) == "dcp.platform.runtime.v6";
}

}  // namespace

/** @brief 排他锁描述符持有至 Close；不删除锁文件，避免产生不同锁 inode */
struct RuntimeDb::OwnerLock
{
    explicit OwnerLock(const std::filesystem::path& path)
        : descriptor(open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600))
    {
    }
    ~OwnerLock()
    {
        if (descriptor >= 0) {
            close(descriptor);
        }
    }
    OwnerLock(const OwnerLock&) = delete;
    OwnerLock& operator=(const OwnerLock&) = delete;
    int descriptor;
};

RuntimeDb::RuntimeDb(RuntimeDbOptions options)
    : m_options(std::move(options))
{
}

RuntimeDb::~RuntimeDb()
{
    Close();
}

RuntimeDbInitResult RuntimeDb::Initialize(int ownerPid)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const bool requestedReady = m_ownerPid == ownerPid && !m_available && m_requestedReady;
    CloseLocked();

    if (ownerPid <= 0 || m_options.dbPath.empty() ||
        (m_options.mode != "master" && m_options.mode != "standalone" && m_options.mode != "platform")) {
        WARNLOG("RuntimeDb 初始化参数无效");
        return RuntimeDbInitResult::kProjectionUnavailable;
    }

    std::error_code pathError;
    const auto absolutePath = std::filesystem::absolute(m_options.dbPath, pathError);
    if (pathError) {
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    const auto canonicalPath = std::filesystem::weakly_canonical(absolutePath, pathError);
    if (pathError) {
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    std::filesystem::create_directories(canonicalPath.parent_path(), pathError);
    if (pathError) {
        WARNLOG("RuntimeDb 创建目录失败：%s", pathError.message().c_str());
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    m_options.dbPath = canonicalPath;
    m_ownerPid = ownerPid;
    m_requestedReady = requestedReady;
    if (!m_ownerLock) {
        auto ownerLock = std::make_unique<OwnerLock>(canonicalPath.string() + ".lock");
        if (ownerLock->descriptor < 0) {
            WARNLOG("RuntimeDb 无法打开所有权锁：%s", canonicalPath.c_str());
            return RuntimeDbInitResult::kProjectionUnavailable;
        }
        if (flock(ownerLock->descriptor, LOCK_EX | LOCK_NB) != 0) {
            const int lockError = errno;
            if (lockError == EWOULDBLOCK || lockError == EAGAIN) {
                WARNLOG("RuntimeDb 已由其他进程占用：%s", canonicalPath.c_str());
                return RuntimeDbInitResult::kOwnerConflict;
            }
            WARNLOG("RuntimeDb 无法取得所有权锁：%s", canonicalPath.c_str());
            return RuntimeDbInitResult::kProjectionUnavailable;
        }
        m_ownerLock = std::move(ownerLock);
    }

    if (!CanReplaceProjection(m_options.dbPath)) {
        WARNLOG("保留旧库或非受管库，不重建投影：%s；请配置新的platform_runtime_v6.db路径", m_options.dbPath.c_str());
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    // 取得锁并确认schema6受管标记后才重建；旧库及非投影文件不删除。
    if (!RemoveProjectionFile(m_options.dbPath) || !RemoveProjectionFile(m_options.dbPath.string() + "-wal") ||
        !RemoveProjectionFile(m_options.dbPath.string() + "-shm")) {
        return RuntimeDbInitResult::kProjectionUnavailable;
    }

    const int openResult = sqlite3_open_v2(
        m_options.dbPath.c_str(), &m_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr
    );
    if (openResult != SQLITE_OK) {
        WARNLOG("RuntimeDb 打开失败：%s", m_db != nullptr ? sqlite3_errmsg(m_db) : "未知错误");
        CloseLocked();
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    // WAL 下写-写竞争仅可能来自本进程外；给外部操作留出合理等待窗口
    sqlite3_busy_timeout(m_db, 100);

    if (!CreateSchemaLocked()) {
        CloseLocked();
        return RuntimeDbInitResult::kProjectionUnavailable;
    }

    constexpr const char* kMetaSql =
        "INSERT OR REPLACE INTO runtime_meta(singleton, owner_pid, mode, ready) VALUES(1, ?, ?, 0)";
    Statement statement = Prepare(m_db, kMetaSql);
    if (!statement || sqlite3_bind_int(statement.get(), 1, ownerPid) != SQLITE_OK ||
        !BindText(statement.get(), 2, m_options.mode) || sqlite3_step(statement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 写入进程元数据失败：%s", sqlite3_errmsg(m_db));
        statement.reset();
        CloseLocked();
        return RuntimeDbInitResult::kProjectionUnavailable;
    }

    m_available = true;
    INFOLOG("RuntimeDb 已初始化：%s", m_options.dbPath.c_str());
    return RuntimeDbInitResult::kReady;
}

bool RuntimeDb::SetReady(bool ready)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_requestedReady = ready;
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

bool RuntimeDb::WriteOperationsLocked(const PluginInstanceAdvertisement& instance)
{
    constexpr const char* kInsert = "INSERT INTO operation_runtime VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)";
    const auto& advertisement = instance.advertisement;
    for (const auto& operation : advertisement.definition.operations) {
        const auto enabled = std::find_if(
            advertisement.enabledOperations.begin(), advertisement.enabledOperations.end(),
            [&](const auto& capability) { return capability.operation == operation.name; }
        );
        const bool isEnabled = enabled != advertisement.enabledOperations.end();
        auto insert = Prepare(m_db, kInsert);
        const auto encoding = [](execution_contract::PayloadEncoding value) {
            return value == execution_contract::PayloadEncoding::kJson ? std::string("json") : std::string("protobuf");
        };
        if (!insert || !BindText(insert.get(), 1, instance.instanceId) || !BindText(insert.get(), 2, operation.name) ||
            !BindText(insert.get(), 3, operation.kind == PluginOperationKind::kWorkflow ? "Workflow" : "Compute") ||
            !BindText(
                insert.get(), 4, operation.visibility == PluginOperationVisibility::kPublic ? "Public" : "Internal"
            ) ||
            !BindText(insert.get(), 5, operation.input.id) ||
            sqlite3_bind_int64(insert.get(), 6, operation.input.version) != SQLITE_OK ||
            !BindText(insert.get(), 7, encoding(operation.input.encoding)) ||
            !BindText(insert.get(), 8, operation.output.id) ||
            sqlite3_bind_int64(insert.get(), 9, operation.output.version) != SQLITE_OK ||
            !BindText(insert.get(), 10, encoding(operation.output.encoding)) ||
            sqlite3_bind_int(insert.get(), 11, isEnabled ? 1 : 0) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 12, static_cast<sqlite3_int64>(isEnabled ? enabled->maxInputBytes : 0)) !=
                SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 13, static_cast<sqlite3_int64>(isEnabled ? enabled->maxResultBytes : 0)) !=
                SQLITE_OK ||
            !StepDoneLocked(insert.get(), "写入操作能力")) {
            return false;
        }
    }
    return true;
}
bool RuntimeDb::WritePluginsLocked(
    const std::string& endpoint, const std::vector<PluginInstanceAdvertisement>& instances
)
{
    constexpr const char* kInsertSql = "INSERT INTO plugin_runtime VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
    for (const auto& instance : instances) {
        const auto& advertisement = instance.advertisement;
        const auto& descriptor = advertisement.definition;
        nlohmann::json operations = nlohmann::json::array();
        nlohmann::json enabled = nlohmann::json::array();
        const auto schema = [](const PayloadSchema& value) {
            return nlohmann::json{
                {"id", value.id},
                {"version", value.version},
                {"encoding", value.encoding == execution_contract::PayloadEncoding::kJson ? "json" : "protobuf"}
            };
        };
        for (const auto& operation : descriptor.operations) {
            operations.push_back(
                {{"name", operation.name},
                 {"input", schema(operation.input)},
                 {"output", schema(operation.output)},
                 {"kind", operation.kind == PluginOperationKind::kWorkflow ? "Workflow" : "Compute"},
                 {"visibility", operation.visibility == PluginOperationVisibility::kPublic ? "Public" : "Internal"}}
            );
        }
        for (const auto& capability : advertisement.enabledOperations) {
            enabled.push_back(
                {{"operation", capability.operation},
                 {"max_input_bytes", capability.maxInputBytes},
                 {"max_result_bytes", capability.maxResultBytes}}
            );
        }
        const auto operationsText = operations.dump();
        const auto enabledText = enabled.dump();
        const auto& limits = descriptor.limits;
        auto insert = Prepare(m_db, kInsertSql);
        if (!insert || !BindText(insert.get(), 1, endpoint) ||
            !BindText(insert.get(), 2, descriptor.release.pluginId) ||
            !BindText(insert.get(), 3, descriptor.release.version) ||
            !BindText(insert.get(), 4, descriptor.release.packageDigest) ||
            !BindText(insert.get(), 5, instance.instanceId) || !BindText(insert.get(), 6, instance.rpcEndpoint) ||
            !BindText(insert.get(), 7, instance.instanceName) ||
            !BindText(insert.get(), 8, descriptor.metadata.displayName) ||
            !BindText(insert.get(), 9, std::string(PluginSourceName(descriptor.metadata.source))) ||
            !BindText(insert.get(), 10, descriptor.metadata.adapter) || !BindText(insert.get(), 11, operationsText) ||
            !BindText(insert.get(), 12, enabledText) ||
            sqlite3_bind_int64(insert.get(), 13, static_cast<sqlite3_int64>(advertisement.maxLiveSessions)) !=
                SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 14, static_cast<sqlite3_int64>(limits.maxRunning)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 15, static_cast<sqlite3_int64>(limits.maxQueued)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 16, static_cast<sqlite3_int64>(limits.maxQueuedBytes)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 17, static_cast<sqlite3_int64>(limits.maxInputBytes)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 18, static_cast<sqlite3_int64>(limits.maxResultBytes)) != SQLITE_OK ||
            !StepDoneLocked(insert.get(), "写入插件实例") || !WriteOperationsLocked(instance)) {
            return false;
        }
    }
    return true;
}
bool RuntimeDb::ReconcileNodes(const std::vector<NodeSnapshot>& workers)
{
    int ownerPid = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_db) {
            ownerPid = m_ownerPid;
        }
    }
    if (ownerPid != 0 && Initialize(ownerPid) != RuntimeDbInitResult::kReady) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_db || (!m_available && !CreateSchemaLocked()) || !BeginLocked()) {
        return false;
    }
    auto ready = Prepare(m_db, "UPDATE runtime_meta SET ready=? WHERE singleton=1");
    if (!ready || sqlite3_bind_int(ready.get(), 1, m_requestedReady ? 1 : 0) != SQLITE_OK ||
        !StepDoneLocked(ready.get(), "对账就绪状态")) {
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }
    // 保留历史离线行，但插件投影只保留本次权威快照中的在线容量。
    if (!ExecuteLocked("UPDATE worker_runtime SET status='OFFLINE'") || !ExecuteLocked("DELETE FROM plugin_runtime")) {
        RollbackLocked();
        MarkUnavailableLocked();
        return false;
    }
    constexpr const char* kReplaceSql =
        "INSERT INTO worker_runtime VALUES(?,?,?,?) ON CONFLICT(worker_endpoint) DO UPDATE SET "
        "worker_instance_id=excluded.worker_instance_id, projection_sequence=excluded.projection_sequence, "
        "status=excluded.status";
    for (const auto& entry : workers) {
        auto statement = Prepare(m_db, kReplaceSql);
        if (!statement || !BindText(statement.get(), 1, entry.session.endpoint) ||
            !BindText(statement.get(), 2, entry.session.instanceId) ||
            sqlite3_bind_int64(statement.get(), 3, static_cast<sqlite3_int64>(entry.sequence)) != SQLITE_OK ||
            !BindText(statement.get(), 4, entry.online ? "ONLINE" : "OFFLINE") ||
            !StepDoneLocked(statement.get(), "对账 Worker") ||
            (entry.online && !WritePluginsLocked(entry.session.endpoint, entry.instances))) {
            RollbackLocked();
            MarkUnavailableLocked();
            return false;
        }
    }
    if (!CommitLocked()) {
        return false;
    }
    m_available = true;
    return true;
}

void RuntimeDb::Close()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    CloseLocked();
    m_ownerLock.reset();
    m_ownerPid = 0;
    m_requestedReady = false;
}

bool RuntimeDb::IsAvailable() const
{
    return m_available.load(std::memory_order_acquire);
}

bool RuntimeDb::CreateSchemaLocked()
{
    if (!ExecuteLocked(kSchemaSql)) {
        WARNLOG("RuntimeDb 创建 Schema 失败：%s", m_db != nullptr ? sqlite3_errmsg(m_db) : "未知错误");
        return false;
    }
    if (m_ownerPid > 0) {
        auto metadata =
            Prepare(m_db, "INSERT OR IGNORE INTO runtime_meta(singleton,owner_pid,mode,ready) VALUES(1,?,?,?)");
        if (!metadata || sqlite3_bind_int(metadata.get(), 1, m_ownerPid) != SQLITE_OK ||
            !BindText(metadata.get(), 2, m_options.mode) ||
            sqlite3_bind_int(metadata.get(), 3, m_requestedReady ? 1 : 0) != SQLITE_OK ||
            !StepDoneLocked(metadata.get(), "恢复受管投影元数据")) {
            return false;
        }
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
    char* errorMessage = nullptr;
    const int result = sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, &errorMessage);
    if (result == SQLITE_OK) {
        return true;
    }
    WARNLOG("RuntimeDb 开启事务失败：%s", errorMessage != nullptr ? errorMessage : "未知错误");
    sqlite3_free(errorMessage);
    if (!IsBusyCode(result)) {
        MarkUnavailableLocked();
    }
    return false;
}

bool RuntimeDb::CommitLocked()
{
    char* errorMessage = nullptr;
    const int result = sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, &errorMessage);
    if (result == SQLITE_OK) {
        return true;
    }
    WARNLOG("RuntimeDb 提交事务失败：%s", errorMessage != nullptr ? errorMessage : "未知错误");
    sqlite3_free(errorMessage);
    RollbackLocked();
    if (!IsBusyCode(result)) {
        MarkUnavailableLocked();
    }
    return false;
}

bool RuntimeDb::StepDoneLocked(sqlite3_stmt* statement, const char* what)
{
    const int result = sqlite3_step(statement);
    if (result == SQLITE_DONE) {
        return true;
    }
    WARNLOG("RuntimeDb %s失败：%s", what, sqlite3_errmsg(m_db));
    if (!IsBusyCode(result)) {
        MarkUnavailableLocked();
    }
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
        m_available = false;
    }
}

}  // namespace dcp
