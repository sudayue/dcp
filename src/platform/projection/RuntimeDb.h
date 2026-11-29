/**
 * @file RuntimeDb.h
 * @brief Platform 本机只写运维投影。
 *
 * RuntimeDb 把本机 PluginDirectory 与控制侧 NodeDirectory 的状态分别投影到 SQLite，供运维
 * 工具只读查询。内存目录才是业务权威；任何投影失败都不得
 * 回滚注册、快照、路由或 Job 状态。
 */

#ifndef DCP_PLATFORM_PROJECTION_RUNTIME_DB_H
#define DCP_PLATFORM_PROJECTION_RUNTIME_DB_H

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <bthread/mutex.h>

#include "contracts/PluginRegistration.h"
#include "node/NodeTypes.h"

struct sqlite3;
struct sqlite3_stmt;

#include "RuntimeDbOptions.h"

namespace dcp {

/** @brief 启动时区分 owner 冲突与可降级的投影故障 */
enum class RuntimeDbInitResult
{
    kReady,
    kOwnerConflict,
    kProjectionUnavailable,
};

/**
 * @brief 本机运行状态投影数据库
 *
 * 单个 SQLite 连接由内部互斥量串行使用。Initialize 仅重建版本与受管标记匹配的格式 7 至 14 投影，并以
 * ready=0 重建；调用方在全部核心服务启动后设置 ready=1，在开始停止时先
 * 设置 ready=0。写失败会将投影标记为不可用，但不会影响业务状态。
 */
struct RuntimeDbIdentity
{
    std::string instanceId;
    std::string role = "control";
    std::string endpoint;
    std::uint64_t startTicks = 0;
};

/** @brief 两种独立来源的运维快照；local 直接取自本机 PluginDirectory。 */
struct RuntimeSnapshot
{
    std::vector<NodeSnapshot> cluster;
    std::optional<NodeSnapshot> local;

    /** @brief 按节点快照值及现有目录顺序比较两个独立来源。 */
    bool operator==(const RuntimeSnapshot& other) const noexcept(false) = default;
};

class RuntimeDb final
{
public:
    explicit RuntimeDb(RuntimeDbOptions options);
    ~RuntimeDb();

    RuntimeDb(const RuntimeDb&) = delete;
    RuntimeDb& operator=(const RuntimeDb&) = delete;

    /** @brief 核验格式与受管标记后重建格式 14、ready=0；未知或标记不匹配的文件保持原样。 */
    RuntimeDbInitResult Initialize(int ownerPid, RuntimeDbIdentity identity = {});

    /** @brief 请求就绪随下次完整快照提交；撤销就绪立即写入，失败保留请求供后台重试。 */
    bool SetReady(bool ready);

    /** @brief 单事务对账权威快照，缺失会话标记离线；未提交退出（含异常）回滚，失败可重试。 */
    bool ReconcileNodes(
        const std::vector<NodeSnapshot>& workers, const std::optional<NodeSnapshot>& local = std::nullopt
    );

    /** @brief 已核对来源内容未变时刷新提交元数据；无已提交快照或写失败返回 false，须完整对账。 */
    bool RefreshSnapshot();

    /** @brief 关闭连接；可重复调用 */
    void Close();

    /** @brief 当前投影连接是否仍可写 */
    bool IsAvailable() const;

private:
    RuntimeDbInitResult AcquireOwnerLockLocked(const std::filesystem::path& canonicalPath);
    bool OpenFreshDatabaseLocked();
    bool WriteMetadataLocked();
    bool WriteNodeLocked(const NodeSnapshot& node, std::string_view scope);
    bool WritePluginsLocked(
        const std::string& endpoint, const std::vector<PluginInstanceAdvertisement>& instances, std::string_view scope
    );
    bool WriteOperationsLocked(const PluginInstanceAdvertisement& instance, std::string_view scope);
    bool CreateSchemaLocked();
    bool ExecuteLocked(const char* sql);
    bool BeginLocked();
    bool CommitLocked();
    bool StepDoneLocked(sqlite3_stmt* statement, const char* what);
    void MarkUnavailableLocked();
    void CloseLocked();

    struct OwnerLock;
    std::unique_ptr<OwnerLock> m_ownerLock;
    RuntimeDbOptions m_options;
    mutable bthread::Mutex m_mutex;
    struct ConnectionCloser
    {
        void operator()(sqlite3* connection) const noexcept;
    };
    std::unique_ptr<sqlite3, ConnectionCloser> m_db;
    std::atomic<bool> m_available{false};
    int m_ownerPid = 0;
    RuntimeDbIdentity m_identity;
    bool m_requestedReady = false;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_PROJECTION_RUNTIME_DB_H
