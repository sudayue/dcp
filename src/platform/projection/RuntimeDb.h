/**
 * @file RuntimeDb.h
 * @brief Master/Standalone 本机只写运维投影
 *
 * RuntimeDb 只把 Worker 与 Plugin 的当前运行状态投影到 SQLite，供 dcpctl 等
 * 外部工具只读查询。内存中的 NodeService 才是业务权威；任何投影失败都不得
 * 回滚注册、快照、路由或 Job 状态。
 */

#ifndef DCP_PLATFORM_PROJECTION_RUNTIME_DB_H
#define DCP_PLATFORM_PROJECTION_RUNTIME_DB_H

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <bthread/mutex.h>

#include "contracts/PluginContract.h"
#include "platform/node/PluginPublication.h"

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
 * 单个 SQLite 连接由内部互斥量串行使用。Initialize仅重建已核验schema6标记的受管投影并以
 * ready=0 重建；调用方在全部核心服务启动后设置 ready=1，在开始停止时先
 * 设置 ready=0。写失败会将投影标记为不可用，但不会影响业务状态。
 */
struct NodeSnapshot;

class RuntimeDb final
{
public:
    explicit RuntimeDb(RuntimeDbOptions options);
    ~RuntimeDb();

    RuntimeDb(const RuntimeDb&) = delete;
    RuntimeDb& operator=(const RuntimeDb&) = delete;

    /** @brief 核验受管标记后重建并以ready=0初始化；旧schema或非受管文件保持原样并降级投影。 */
    RuntimeDbInitResult Initialize(int ownerPid);

    /** @brief 更新进程就绪状态 */
    bool SetReady(bool ready);

    /** @brief 单事务对账权威快照，缺失会话标记离线；失败可重试并修复 Schema。 */
    bool ReconcileNodes(const std::vector<NodeSnapshot>& workers);

    /** @brief 关闭连接；可重复调用 */
    void Close();

    /** @brief 当前投影连接是否仍可写 */
    bool IsAvailable() const;

private:
    bool WritePluginsLocked(const std::string& endpoint, const std::vector<PluginInstanceAdvertisement>& instances);
    bool WriteOperationsLocked(const PluginInstanceAdvertisement& instance);
    bool CreateSchemaLocked();
    bool ExecuteLocked(const char* sql);
    bool BeginLocked();
    bool CommitLocked();
    bool StepDoneLocked(sqlite3_stmt* statement, const char* what);
    void RollbackLocked();
    void MarkUnavailableLocked();
    void CloseLocked();

    struct OwnerLock;
    std::unique_ptr<OwnerLock> m_ownerLock;
    RuntimeDbOptions m_options;
    mutable bthread::Mutex m_mutex;
    sqlite3* m_db = nullptr;
    std::atomic<bool> m_available{false};
    int m_ownerPid = 0;
    bool m_requestedReady = false;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_PROJECTION_RUNTIME_DB_H
