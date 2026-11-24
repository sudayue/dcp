/**
 * @file RuntimeDb.cpp
 * @brief 格式14 节点、插件实例与操作能力单向投影，不参与路由。
 */

#include "RuntimeDb.h"

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <butil/memory/scope_guard.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/file.h>
#include <unistd.h>

#include "contracts/PluginRegistration.h"
#include "infra/file/UniqueFileDescriptor.h"
#include "infra/log/Log.h"
#include "node/NodeDirectory.h"

namespace dcp {
namespace {

constexpr const char* kSchemaSql = R"(
PRAGMA user_version = 15;
PRAGMA foreign_keys = ON;
-- WAL 模式：本进程单写 + dcpctl 等外部工具只读，读写不再互斥，
-- 避免外部慢查询阻塞写入触发 BUSY 永久降级
PRAGMA journal_mode = WAL;

CREATE TABLE IF NOT EXISTS runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    owner_pid INTEGER NOT NULL CHECK (owner_pid > 0),
    owner_start_ticks INTEGER CHECK(owner_start_ticks > 0),
    mode TEXT NOT NULL CHECK (mode IN ('master', 'standalone', 'platform')),
    ready INTEGER NOT NULL CHECK (ready IN (0, 1)),
    projection_kind TEXT NOT NULL DEFAULT 'dcp.platform.runtime.v15' CHECK (projection_kind='dcp.platform.runtime.v15'),
    owner_instance_id TEXT NOT NULL,
    role TEXT NOT NULL CHECK(role IN ('control','execution','combined')),
    node_endpoint TEXT NOT NULL,
    snapshot_sequence INTEGER NOT NULL DEFAULT 0 CHECK(snapshot_sequence >= 0),
    committed_at_ms INTEGER NOT NULL DEFAULT 0,
    committed_monotonic_ms INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS worker_runtime (
    scope TEXT NOT NULL CHECK(scope IN ('local','cluster')),
    worker_endpoint TEXT NOT NULL,
    worker_instance_id TEXT NOT NULL,
    projection_sequence INTEGER NOT NULL CHECK (projection_sequence > 0),
    status TEXT NOT NULL CHECK (status IN ('ONLINE', 'OFFLINE')),
    PRIMARY KEY(scope, worker_endpoint)
);

CREATE TABLE IF NOT EXISTS plugin_runtime (
    scope TEXT NOT NULL CHECK(scope IN ('local','cluster')),
    worker_endpoint TEXT NOT NULL,
    plugin_id TEXT NOT NULL,
    version TEXT NOT NULL,
    plugin_instance_id TEXT NOT NULL,
    plugin_endpoint TEXT NOT NULL,
    instance_name TEXT NOT NULL,
    display_name TEXT NOT NULL,
    published_max_active_executions INTEGER NOT NULL CHECK (published_max_active_executions > 0),
    published_max_queued_tasks INTEGER NOT NULL CHECK (published_max_queued_tasks >= 0),
    published_max_queued_input_bytes INTEGER NOT NULL CHECK (published_max_queued_input_bytes >= 0),
    published_max_input_bytes INTEGER NOT NULL CHECK (published_max_input_bytes > 0),
    published_max_result_bytes INTEGER NOT NULL CHECK (published_max_result_bytes > 0),
    effective_max_active_executions INTEGER NOT NULL CHECK (effective_max_active_executions > 0),
    effective_max_live_sessions INTEGER NOT NULL CHECK (effective_max_live_sessions > 0),
    effective_max_queued_tasks INTEGER CHECK (effective_max_queued_tasks >= 0),
    effective_max_queued_input_bytes INTEGER CHECK (effective_max_queued_input_bytes >= 0),
    process_id INTEGER CHECK(process_id > 0),
    process_start_ticks INTEGER CHECK(process_start_ticks > 0),
    CHECK ((process_id IS NULL) = (process_start_ticks IS NULL)),
    PRIMARY KEY(scope, worker_endpoint, plugin_instance_id),
    UNIQUE(scope, plugin_instance_id),
    FOREIGN KEY(scope, worker_endpoint) REFERENCES worker_runtime(scope, worker_endpoint) ON DELETE CASCADE
);
CREATE TABLE IF NOT EXISTS operation_runtime (
    scope TEXT NOT NULL CHECK(scope IN ('local','cluster')),
    plugin_instance_id TEXT NOT NULL,
    operation TEXT NOT NULL,
    input_encoding TEXT NOT NULL CHECK(input_encoding IN ('json','protobuf','binary','cbor')),
    output_encoding TEXT NOT NULL CHECK(output_encoding IN ('json','protobuf','binary','cbor')),
    enabled INTEGER NOT NULL CHECK(enabled IN (0,1)),
    max_input_bytes INTEGER CHECK(max_input_bytes > 0),
    max_result_bytes INTEGER CHECK(max_result_bytes > 0),
    CHECK ((enabled=1 AND max_input_bytes IS NOT NULL AND max_result_bytes IS NOT NULL) OR
           (enabled=0 AND max_input_bytes IS NULL AND max_result_bytes IS NULL)),
    PRIMARY KEY(scope, plugin_instance_id, operation),
    FOREIGN KEY(scope, plugin_instance_id) REFERENCES plugin_runtime(scope, plugin_instance_id) ON DELETE CASCADE
);
)";

/// BUSY/LOCKED 属于瞬态锁争用：回滚后允许下次投影重试，不永久降级投影模块
bool IsBusyCode(int resultCode)
{
    const int primary = resultCode & 0xFF;
    return primary == SQLITE_BUSY || primary == SQLITE_LOCKED;
}

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Statement Prepare(sqlite3* db, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) != SQLITE_OK) {
        return {nullptr, sqlite3_finalize};
    }
    return {statement, sqlite3_finalize};
}

bool BindText(sqlite3_stmt* statement, int index, std::string_view value)
{
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    // 空视图可能没有 data；仍绑定空 TEXT，不能变成 SQL NULL。
    return sqlite3_bind_text(
               statement, index, value.empty() ? "" : value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT
           ) == SQLITE_OK;
}

std::string_view EncodingName(PayloadEncoding encoding)
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return "json";
        case PayloadEncoding::kProtobuf:
            return "protobuf";
        case PayloadEncoding::kBinary:
            return "binary";
        case PayloadEncoding::kCbor:
            return "cbor";
        case PayloadEncoding::kUnspecified:
            return {};
    }
    return {};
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
    if (!version || sqlite3_step(version.get()) != SQLITE_ROW) {
        return false;
    }
    const int schemaVersion = sqlite3_column_int(version.get(), 0);
    auto marker = Prepare(database, "SELECT projection_kind FROM runtime_meta WHERE singleton=1");
    if (!marker || sqlite3_step(marker.get()) != SQLITE_ROW) {
        return false;
    }
    const auto* text = sqlite3_column_text(marker.get(), 0);
    if (!text) {
        return false;
    }
    // SQLite 文本可以包含 NUL；受管标记必须按完整字节比较，不能接纳截断后恰好匹配的前缀。
    const auto markerBytes = static_cast<std::size_t>(sqlite3_column_bytes(marker.get(), 0));
    const std::string_view projectionKind(reinterpret_cast<const char*>(text), markerBytes);
    return (schemaVersion == 7 && projectionKind == "dcp.platform.runtime.v7") ||
           (schemaVersion == 8 && projectionKind == "dcp.platform.runtime.v8") ||
           (schemaVersion == 9 && projectionKind == "dcp.platform.runtime.v9") ||
           (schemaVersion == 10 && projectionKind == "dcp.platform.runtime.v10") ||
           (schemaVersion == 11 && projectionKind == "dcp.platform.runtime.v11") ||
           (schemaVersion == 12 && projectionKind == "dcp.platform.runtime.v12") ||
           (schemaVersion == 13 && projectionKind == "dcp.platform.runtime.v13") ||
           (schemaVersion == 14 && projectionKind == "dcp.platform.runtime.v14") ||
           (schemaVersion == 15 && projectionKind == "dcp.platform.runtime.v15");
}

}  // namespace

/** @brief 排他锁描述符持有至 Close；不删除锁文件，避免产生不同锁 inode */
struct RuntimeDb::OwnerLock
{
    explicit OwnerLock(const std::filesystem::path& path)
        : descriptor(open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600))
    {
    }
    OwnerLock(const OwnerLock&) = delete;
    OwnerLock& operator=(const OwnerLock&) = delete;
    file::UniqueFileDescriptor descriptor;
};

void RuntimeDb::ConnectionCloser::operator()(sqlite3* connection) const noexcept
{
    // 既有关闭政策保持不变；语句和事务已在连接拥有者释放前结束。
    static_cast<void>(sqlite3_close(connection));
}

RuntimeDb::RuntimeDb(RuntimeDbOptions options)
    : m_options(std::move(options))
{
}

RuntimeDb::~RuntimeDb()
{
    Close();
}

RuntimeDbInitResult RuntimeDb::Initialize(int ownerPid, RuntimeDbIdentity identity)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const bool requestedReady = m_ownerPid == ownerPid && m_identity.instanceId == identity.instanceId &&
                                m_identity.startTicks == identity.startTicks && !m_available && m_requestedReady;
    CloseLocked();

    if (ownerPid <= 0 || m_options.dbPath.empty() ||
        (m_options.mode != "master" && m_options.mode != "standalone" && m_options.mode != "platform")) {
        WARNLOG("RuntimeDb 初始化参数无效");
        return RuntimeDbInitResult::kProjectionUnavailable;
    }

    // 路径或连接的瞬态失败也保留本代身份，后台才能在条件恢复后重新初始化。
    m_ownerPid = ownerPid;
    m_identity = std::move(identity);
    m_requestedReady = requestedReady;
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
    if (!m_ownerLock) {
        auto ownerLock = std::make_unique<OwnerLock>(canonicalPath.string() + ".lock");
        if (ownerLock->descriptor.Get() < 0) {
            WARNLOG("RuntimeDb 无法打开所有权锁：%s", canonicalPath.c_str());
            return RuntimeDbInitResult::kProjectionUnavailable;
        }
        if (flock(ownerLock->descriptor.Get(), LOCK_EX | LOCK_NB) != 0) {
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
        WARNLOG(
            "保留未知库或标记不匹配的库，不重建投影：%s；请配置新的platform_runtime_v15.db路径",
            m_options.dbPath.c_str()
        );
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    // 取得锁并确认版本与受管标记匹配后才重建；未知库及非投影文件不删除。
    if (!RemoveProjectionFile(m_options.dbPath) || !RemoveProjectionFile(m_options.dbPath.string() + "-wal") ||
        !RemoveProjectionFile(m_options.dbPath.string() + "-shm")) {
        return RuntimeDbInitResult::kProjectionUnavailable;
    }

    sqlite3* connection = nullptr;
    const int openResult = sqlite3_open_v2(
        m_options.dbPath.c_str(), &connection, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr
    );
    // SQLite 打开失败仍可能交付待关闭句柄，必须先接管再处理错误。
    m_db.reset(connection);
    if (openResult != SQLITE_OK) {
        WARNLOG("RuntimeDb 打开失败：%s", m_db ? sqlite3_errmsg(m_db.get()) : "未知错误");
        CloseLocked();
        return RuntimeDbInitResult::kProjectionUnavailable;
    }
    // WAL 下写-写竞争仅可能来自本进程外；给外部操作留出合理等待窗口
    sqlite3_busy_timeout(m_db.get(), 100);

    if (!CreateSchemaLocked()) {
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
    if (!m_available || !m_db) {
        return false;
    }

    if (ready) {
        return true;
    }
    Statement statement = Prepare(m_db.get(), "UPDATE runtime_meta SET ready = ? WHERE singleton = 1");
    if (!statement || sqlite3_bind_int(statement.get(), 1, ready ? 1 : 0) != SQLITE_OK ||
        sqlite3_step(statement.get()) != SQLITE_DONE) {
        WARNLOG("RuntimeDb 更新 ready 失败：%s", sqlite3_errmsg(m_db.get()));
        MarkUnavailableLocked();
        return false;
    }
    return true;
}

bool RuntimeDb::WriteOperationsLocked(const PluginInstanceAdvertisement& instance, std::string_view scope)
{
    constexpr const char* kInsert = "INSERT INTO operation_runtime VALUES(?,?,?,?,?,?,?,?)";
    const auto& advertisement = instance.advertisement;
    if (advertisement.contract.operations.empty()) {
        return true;
    }
    auto insert = Prepare(m_db.get(), kInsert);
    for (const auto& operation : advertisement.contract.operations) {
        const auto* enabled = advertisement.FindOperation(operation.name);
        const bool isEnabled = enabled != nullptr;
        // reset 保留编译结果；每行完整重绑八个字段，禁用项显式绑定 NULL。
        if (!insert || sqlite3_reset(insert.get()) != SQLITE_OK || !BindText(insert.get(), 1, scope) ||
            !BindText(insert.get(), 2, instance.instanceId) || !BindText(insert.get(), 3, operation.name) ||
            !BindText(insert.get(), 4, EncodingName(operation.inputEncoding)) ||
            !BindText(insert.get(), 5, EncodingName(operation.outputEncoding)) ||
            sqlite3_bind_int(insert.get(), 6, isEnabled ? 1 : 0) != SQLITE_OK ||
            (isEnabled ? sqlite3_bind_int64(insert.get(), 7, static_cast<sqlite3_int64>(enabled->maxInputBytes))
                       : sqlite3_bind_null(insert.get(), 7)) != SQLITE_OK ||
            (isEnabled ? sqlite3_bind_int64(insert.get(), 8, static_cast<sqlite3_int64>(enabled->maxResultBytes))
                       : sqlite3_bind_null(insert.get(), 8)) != SQLITE_OK ||
            !StepDoneLocked(insert.get(), "写入操作能力")) {
            return false;
        }
    }
    return true;
}
bool RuntimeDb::WritePluginsLocked(
    const std::string& endpoint, const std::vector<PluginInstanceAdvertisement>& instances, std::string_view scope
)
{
    constexpr const char* kInsertSql = "INSERT INTO plugin_runtime VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
    if (instances.empty()) {
        return true;
    }
    auto insert = Prepare(m_db.get(), kInsertSql);
    for (const auto& instance : instances) {
        const auto& advertisement = instance.advertisement;
        const auto& descriptor = advertisement.contract;
        const auto& limits = advertisement.publishedLimits;
        if (!insert || sqlite3_reset(insert.get()) != SQLITE_OK || !BindText(insert.get(), 1, scope) ||
            !BindText(insert.get(), 2, endpoint) || !BindText(insert.get(), 3, descriptor.release.pluginId) ||
            !BindText(insert.get(), 4, descriptor.release.version) || !BindText(insert.get(), 5, instance.instanceId) ||
            !BindText(insert.get(), 6, instance.rpcEndpoint) || !BindText(insert.get(), 7, instance.instanceName) ||
            !BindText(insert.get(), 8, advertisement.displayName) ||
            sqlite3_bind_int64(insert.get(), 9, static_cast<sqlite3_int64>(limits.maxActiveExecutions)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 10, static_cast<sqlite3_int64>(limits.maxQueuedTasks)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 11, static_cast<sqlite3_int64>(limits.maxQueuedInputBytes)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 12, static_cast<sqlite3_int64>(limits.maxInputBytes)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 13, static_cast<sqlite3_int64>(limits.maxResultBytes)) != SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 14, static_cast<sqlite3_int64>(advertisement.maxActiveExecutions)) !=
                SQLITE_OK ||
            sqlite3_bind_int64(insert.get(), 15, static_cast<sqlite3_int64>(advertisement.maxLiveSessions)) !=
                SQLITE_OK ||
            // 公共 v14 不报告实例实际队列配置，不能用发布上限代替。
            sqlite3_bind_null(insert.get(), 16) != SQLITE_OK || sqlite3_bind_null(insert.get(), 17) != SQLITE_OK ||
            (instance.processId ? sqlite3_bind_int64(insert.get(), 18, instance.processId)
                                : sqlite3_bind_null(insert.get(), 18)) != SQLITE_OK ||
            (instance.processStartTicks
                 ? sqlite3_bind_int64(insert.get(), 19, static_cast<sqlite3_int64>(instance.processStartTicks))
                 : sqlite3_bind_null(insert.get(), 19)) != SQLITE_OK ||
            !StepDoneLocked(insert.get(), "写入插件实例") || !WriteOperationsLocked(instance, scope)) {
            return false;
        }
    }
    return true;
}
bool RuntimeDb::WriteNodeLocked(const NodeSnapshot& node, std::string_view scope)
{
    auto statement = Prepare(
        m_db.get(),
        "INSERT INTO worker_runtime VALUES(?,?,?,?,?) ON CONFLICT(scope,worker_endpoint) DO UPDATE SET "
        "worker_instance_id=excluded.worker_instance_id, projection_sequence=excluded.projection_sequence, "
        "status=excluded.status"
    );
    return statement && BindText(statement.get(), 1, scope) && BindText(statement.get(), 2, node.session.endpoint) &&
           BindText(statement.get(), 3, node.session.instanceId) &&
           sqlite3_bind_int64(statement.get(), 4, static_cast<sqlite3_int64>(node.sequence)) == SQLITE_OK &&
           BindText(statement.get(), 5, node.online ? "ONLINE" : "OFFLINE") &&
           StepDoneLocked(statement.get(), "对账节点") &&
           (!node.online || WritePluginsLocked(node.session.endpoint, node.Instances(), scope));
}

bool RuntimeDb::WriteMetadataLocked()
{
    auto ready = Prepare(
        m_db.get(),
        "UPDATE runtime_meta SET ready=?, snapshot_sequence=snapshot_sequence+1, committed_at_ms=?, "
        "committed_monotonic_ms=? WHERE singleton=1"
    );
    const auto utcMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    const auto monotonicMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    if (!ready || sqlite3_bind_int(ready.get(), 1, m_requestedReady ? 1 : 0) != SQLITE_OK ||
        sqlite3_bind_int64(ready.get(), 2, utcMs) != SQLITE_OK ||
        sqlite3_bind_int64(ready.get(), 3, monotonicMs) != SQLITE_OK || !StepDoneLocked(ready.get(), "对账就绪状态")) {
        MarkUnavailableLocked();
        return false;
    }
    return true;
}

bool RuntimeDb::ReconcileNodes(const std::vector<NodeSnapshot>& workers, const std::optional<NodeSnapshot>& local)
{
    int ownerPid = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_db) {
            ownerPid = m_ownerPid;
        }
    }
    if (ownerPid != 0 && Initialize(ownerPid, m_identity) != RuntimeDbInitResult::kReady) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_db || (!m_available && !CreateSchemaLocked()) || !BeginLocked()) {
        return false;
    }
    // 借用连接的回滚守卫在连接锁内析构，覆盖 SQL 失败和 C++ 异常展开。
    auto rollback = butil::MakeScopeGuard([this] { sqlite3_exec(m_db.get(), "ROLLBACK", nullptr, nullptr, nullptr); });
    if (!WriteMetadataLocked()) {
        return false;
    }
    // 保留历史离线行，但插件投影只保留本次权威快照中的在线容量。
    if (!ExecuteLocked("UPDATE worker_runtime SET status='OFFLINE'") || !ExecuteLocked("DELETE FROM plugin_runtime")) {
        MarkUnavailableLocked();
        return false;
    }
    for (const auto& entry : workers) {
        if (!WriteNodeLocked(entry, "cluster")) {
            return false;
        }
    }
    if (local && !WriteNodeLocked(*local, "local")) {
        return false;
    }
    if (!CommitLocked()) {
        return false;
    }
    rollback.dismiss();
    m_available = true;
    return true;
}

bool RuntimeDb::RefreshSnapshot()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_available || !m_db || !BeginLocked()) {
        return false;
    }
    auto rollback = butil::MakeScopeGuard([this] { sqlite3_exec(m_db.get(), "ROLLBACK", nullptr, nullptr, nullptr); });
    auto committed = Prepare(m_db.get(), "SELECT snapshot_sequence FROM runtime_meta WHERE singleton=1");
    const bool hasCommittedSnapshot =
        committed && sqlite3_step(committed.get()) == SQLITE_ROW && sqlite3_column_int64(committed.get(), 0) > 0;
    if (!hasCommittedSnapshot) {
        return false;
    }
    if (!WriteMetadataLocked() || !CommitLocked()) {
        return false;
    }
    rollback.dismiss();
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
        WARNLOG("RuntimeDb 创建 Schema 失败：%s", m_db ? sqlite3_errmsg(m_db.get()) : "未知错误");
        return false;
    }
    if (m_ownerPid > 0) {
        auto metadata = Prepare(
            m_db.get(),
            "INSERT OR IGNORE INTO "
            "runtime_meta(singleton,owner_pid,mode,ready,owner_instance_id,role,node_endpoint,owner_start_ticks) "
            "VALUES(1,?,?,0,?,?,?,?)"
        );
        if (!metadata || sqlite3_bind_int(metadata.get(), 1, m_ownerPid) != SQLITE_OK ||
            !BindText(metadata.get(), 2, m_options.mode) || !BindText(metadata.get(), 3, m_identity.instanceId) ||
            !BindText(metadata.get(), 4, m_identity.role) || !BindText(metadata.get(), 5, m_identity.endpoint) ||
            (m_identity.startTicks
                 ? sqlite3_bind_int64(metadata.get(), 6, static_cast<sqlite3_int64>(m_identity.startTicks))
                 : sqlite3_bind_null(metadata.get(), 6)) != SQLITE_OK ||
            !StepDoneLocked(metadata.get(), "恢复受管投影元数据")) {
            return false;
        }
    }
    return true;
}

bool RuntimeDb::ExecuteLocked(const char* sql)
{
    const int result = sqlite3_exec(m_db.get(), sql, nullptr, nullptr, nullptr);
    if (result != SQLITE_OK) {
        WARNLOG("RuntimeDb SQL 执行失败：%s", sqlite3_errmsg(m_db.get()));
        return false;
    }
    return true;
}

bool RuntimeDb::BeginLocked()
{
    const int result = sqlite3_exec(m_db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    if (result == SQLITE_OK) {
        return true;
    }
    WARNLOG("RuntimeDb 开启事务失败：%s", sqlite3_errmsg(m_db.get()));
    if (!IsBusyCode(result)) {
        MarkUnavailableLocked();
    }
    return false;
}

bool RuntimeDb::CommitLocked()
{
    const int result = sqlite3_exec(m_db.get(), "COMMIT", nullptr, nullptr, nullptr);
    if (result == SQLITE_OK) {
        return true;
    }
    WARNLOG("RuntimeDb 提交事务失败：%s", sqlite3_errmsg(m_db.get()));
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
    WARNLOG("RuntimeDb %s失败：%s", what, sqlite3_errmsg(m_db.get()));
    if (!IsBusyCode(result)) {
        MarkUnavailableLocked();
    }
    return false;
}

void RuntimeDb::MarkUnavailableLocked()
{
    m_available = false;
}

void RuntimeDb::CloseLocked()
{
    if (m_db) {
        m_db.reset();
        m_available = false;
    }
}

}  // namespace dcp
