/**
 * @file RuntimeDb.h
 * @brief Master/Standalone 本机只写运维投影
 *
 * RuntimeDb 只把 Worker 与 Plugin 的当前运行状态投影到 SQLite，供 dcpctl 等
 * 外部工具只读查询。内存中的 WorkerService 才是业务权威；任何投影失败都不得
 * 回滚注册、快照、路由或 Job 状态。
 */

#ifndef DCP_MASTER_RUNTIME_RUNTIME_DB_H
#define DCP_MASTER_RUNTIME_RUNTIME_DB_H

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <bthread/mutex.h>

#include "common/Plugin/PluginDescriptor.h"

struct sqlite3;
struct sqlite3_stmt;

#include "RuntimeDbOptions.h"

namespace dcp {

/** @brief Worker 逻辑投影行（C09.1-03 schema v3） */
struct WorkerRuntimeRow
{
    std::string endpoint;
    std::uint64_t sequence = 0;
    std::string instanceId{};
};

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
 * 单个 SQLite 连接由内部互斥量串行使用。Initialize 每次删除旧投影并以
 * ready=0 重建；调用方在全部核心服务启动后设置 ready=1，在开始停止时先
 * 设置 ready=0。写失败会将投影标记为不可用，但不会影响业务状态。
 */
struct WorkerProjection;

class RuntimeDb final
{
public:
    explicit RuntimeDb(RuntimeDbOptions options);
    ~RuntimeDb();

    RuntimeDb(const RuntimeDb&) = delete;
    RuntimeDb& operator=(const RuntimeDb&) = delete;

    /** @brief 删除旧投影并以 ready=0 初始化数据库 */
    RuntimeDbInitResult Initialize(int ownerPid);

    /** @brief 更新进程就绪状态 */
    bool SetReady(bool ready);

    /** @brief 投影已注册但尚无有效投影的 Worker（OFFLINE） */
    bool ProjectWorker(const WorkerRuntimeRow& worker);

    /** @brief 单事务替换 Worker（ONLINE）及其全部 Plugin 逻辑投影 */

    /** @brief 原子投影 v3 完整发布容量描述；每条 profile 独立存储，写失败不影响业务目录。 */
    bool ProjectDescriptors(const WorkerRuntimeRow& worker, const std::vector<PluginDescriptor>& descriptors);

    /** @brief 将 Worker 标记 OFFLINE，并显式删除其全部 Plugin 逻辑行 */
    bool ProjectOffline(const WorkerRuntimeRow& worker);

    /** @brief 单事务对账权威快照，缺失会话标记离线；失败可重试并修复 Schema。 */
    bool ReconcileWorkers(const std::vector<WorkerProjection>& workers);

    /** @brief 关闭连接；可重复调用 */
    void Close();

    /** @brief 当前投影连接是否仍可写 */
    bool IsAvailable() const;

private:
    bool WritePluginsLocked(const WorkerRuntimeRow& worker, const std::vector<PluginDescriptor>& descriptors);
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

#endif  // DCP_MASTER_RUNTIME_RUNTIME_DB_H
