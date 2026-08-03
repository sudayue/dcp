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

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <bthread/mutex.h>

struct sqlite3;

namespace dcp {

inline constexpr const char* kDefaultRuntimeDbPath = "data/plugin_runtime.db";

/** @brief Worker 快照对应的运行投影 */
struct WorkerRuntimeRow
{
    std::string endpoint;
    std::string instanceId;
    std::uint64_t sequence = 0;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
};

/** @brief Plugin 快照对应的运行投影 */
struct PluginRuntimeRow
{
    std::string instanceId;
    std::int64_t pluginId = 0;
    std::int64_t processId = 0;
    std::string rpcEndpoint;
};

/** @brief RuntimeDb 配置 */
struct RuntimeDbOptions
{
    std::filesystem::path dbPath = kDefaultRuntimeDbPath;
    std::string mode = "master";
};

/**
 * @brief 本机运行状态投影数据库
 *
 * 单个 SQLite 连接由内部互斥量串行使用。Initialize 每次删除旧投影并以
 * ready=0 重建；调用方在全部核心服务启动后设置 ready=1，在开始停止时先
 * 设置 ready=0。写失败会将投影标记为不可用，但不会影响业务状态。
 */
class RuntimeDb final
{
public:
    explicit RuntimeDb(RuntimeDbOptions options);
    ~RuntimeDb();

    RuntimeDb(const RuntimeDb&) = delete;
    RuntimeDb& operator=(const RuntimeDb&) = delete;

    /** @brief 删除旧投影并以 ready=0 初始化数据库 */
    bool Initialize(int ownerPid);

    /** @brief 更新进程就绪状态 */
    bool SetReady(bool ready);

    /** @brief 投影已注册但尚无有效快照的 Worker */
    bool ProjectWorker(const WorkerRuntimeRow& worker);

    /** @brief 单事务替换 Worker 及其全部 Plugin 投影 */
    bool ProjectSnapshot(const WorkerRuntimeRow& worker, const std::vector<PluginRuntimeRow>& plugins);

    /** @brief 将 Worker 标记 OFFLINE，并把其 Plugin 标记 UNKNOWN */
    bool ProjectOffline(const WorkerRuntimeRow& worker);

    /** @brief 关闭连接；可重复调用 */
    void Close();

    /** @brief 当前投影连接是否仍可写 */
    bool IsAvailable() const;

private:
    bool CreateSchemaLocked();
    bool ExecuteLocked(const char* sql);
    bool BeginLocked();
    bool CommitLocked();
    void RollbackLocked();
    void MarkUnavailableLocked();
    void CloseLocked();

    RuntimeDbOptions m_options;
    mutable bthread::Mutex m_mutex;
    sqlite3* m_db = nullptr;
    bool m_available = false;
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_RUNTIME_DB_H
