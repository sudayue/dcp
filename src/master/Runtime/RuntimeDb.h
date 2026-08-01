/**
 * @file RuntimeDb.h
 * @brief Master 运行时只读运维投影数据库
 *
 * 基于 SQLite 的运维投影，将 Worker 和 Plugin 状态投影到磁盘数据库，
 * 供外部运维工具查询。写失败不回滚内存状态，不影响路由和 Job。
 */

#ifndef DCP_MASTER_RUNTIME_RUNTIME_DB_H
#define DCP_MASTER_RUNTIME_RUNTIME_DB_H

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct sqlite3;

namespace dcp {

/** @brief Worker 运行时投影行 */
struct WorkerRuntimeRow
{
    std::string workerEndpoint;
    std::string status;
    std::int32_t activeTasks = 0;
    std::int32_t maxTasks = 0;
};

/** @brief Plugin 运行时投影行 */
struct PluginRuntimeRow
{
    std::string instanceId;
    std::int64_t pluginId = 0;
    std::int64_t processId = 0;
    std::string status;
    std::string workerEndpoint;
    std::string rpcEndpoint;
};

/** @brief RuntimeDb 配置选项 */
struct RuntimeDbOptions
{
    std::filesystem::path dbPath = "/run/dcp/plugin_runtime.db";
    std::string mode = "master";
};

/**
 * @brief Master 运行时只读运维投影数据库
 *
 * 每次启动删除旧文件并重建。完整 Snapshot 更新使用单事务。
 * 写失败仅记录日志并标记投影不可用，不改变 WorkerService 内存状态。
 */
class RuntimeDb
{
public:
    /**
     * @brief 构造 RuntimeDb
     * @param options 数据库路径和运行模式配置
     */
    explicit RuntimeDb(RuntimeDbOptions options);

    /** @brief 析构时关闭数据库连接 */
    ~RuntimeDb();

    RuntimeDb(const RuntimeDb&) = delete;
    RuntimeDb& operator=(const RuntimeDb&) = delete;

    /**
     * @brief 初始化数据库：删除旧文件、创建 Schema、写入 runtime_meta
     * @param ownerPid 当前进程 PID
     * @return 初始化成功时返回 true
     */
    bool Initialize(int ownerPid);

    /** @brief 关闭数据库连接 */
    void Close();

    /** @brief 数据库是否处于可用状态 */
    bool IsAvailable() const;

    /**
     * @brief 以单事务 UPSERT Worker 为 ONLINE 并替换其全部 Plugin 行
     * @param worker Worker 运行时行
     * @param plugins 该 Worker 当前全部 Plugin 行
     * @return 写入成功时返回 true；失败时标记投影不可用
     */
    bool UpsertWorkerSnapshot(const WorkerRuntimeRow& worker, const std::vector<PluginRuntimeRow>& plugins);

    /**
     * @brief 将 Worker 标记为 OFFLINE，其 Plugin 标记为 UNKNOWN
     * @param workerEndpoint Worker 端点
     * @return 写入成功时返回 true；失败时标记投影不可用
     */
    bool MarkWorkerOffline(const std::string& workerEndpoint);

    /**
     * @brief 查询全部 Worker 运行时行
     * @return Worker 运行时行列表
     */
    std::vector<WorkerRuntimeRow> QueryWorkers() const;

    /**
     * @brief 查询指定 Worker 的 Plugin 运行时行
     * @param workerEndpoint Worker 端点
     * @return Plugin 运行时行列表
     */
    std::vector<PluginRuntimeRow> QueryPlugins(const std::string& workerEndpoint) const;

private:
    /** @brief 执行 Schema 创建 SQL */
    bool CreateSchema();
    /** @brief 标记投影不可用 */
    void MarkUnavailable();

    RuntimeDbOptions m_options;
    sqlite3* m_db = nullptr;
    bool m_available = false;
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_RUNTIME_DB_H
