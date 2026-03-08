/**
 * @file WorkerStore.h
 * @brief Worker 内存存储头文件
 *
 * 管理 Worker 的注册、心跳和在线状态。根据心跳超时判断 Worker 是否在线。
 *
 * @see dcp::WorkerSnapshot
 */

#ifndef DCP_MANAGER_STORE_WORKER_STORE_H
#define DCP_MANAGER_STORE_WORKER_STORE_H

#include <cstdint>
#include <functional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class WorkerStore
 * @brief Worker 内存存储
 *
 * 管理 Worker 注册、心跳、在线状态。线程安全。
 */
class WorkerStore {
public:
    /**
     * @brief 构造函数
     * @param nowMsProvider 当前时间毫秒回调
     */
    explicit WorkerStore(const std::function<uint64_t()>& nowMsProvider);

    /**
     * @brief 注册 Worker
     * @param request 注册请求
     * @param response 注册响应
     * @param heartbeatIntervalSec 心跳间隔（秒）
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response,
                        uint32_t heartbeatIntervalSec);

    /**
     * @brief 处理 Worker 心跳
     * @param request 心跳请求
     * @param response 心跳响应
     * @param heartbeatTimeoutMs 心跳超时（毫秒）
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response,
                   uint64_t heartbeatTimeoutMs);

    /**
     * @brief 查询 Worker 快照
     * @param endpoint Worker 地址
     * @param heartbeatTimeoutMs 心跳超时（毫秒）
     * @param out 输出快照
     * @return 是否找到
     */
    bool QueryWorker(const std::string& endpoint, uint64_t heartbeatTimeoutMs,
                     WorkerSnapshot* out);

    /**
     * @brief 获取所有 Worker 快照
     * @param heartbeatTimeoutMs 心跳超时（毫秒）
     * @return Worker 快照列表
     */
    std::vector<WorkerSnapshot> GetWorkerSnapshots(uint64_t heartbeatTimeoutMs);

    /**
     * @brief 注销 Worker
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

    /**
     * @brief 获取离线 Worker 地址列表
     */
    std::vector<std::string> GetOfflineWorkerEndpoints(uint64_t heartbeatTimeoutMs);

    /**
     * @brief 按地址移除 Worker
     */
    bool RemoveWorkerByEndpoint(const std::string& endpoint);

    /**
     * @brief 判断 Worker 是否在线
     */
    bool IsWorkerOnline(const std::string& endpoint, uint64_t heartbeatTimeoutMs);

private:
    /**
     * @brief Worker 记录
     */
    struct WorkerRecord {
        std::string endpoint;           ///< Worker 地址
        bool online;                    ///< 是否在线
        uint32_t runningTaskCount;      ///< 运行中任务数
        uint32_t idleSlotCount;         ///< 空闲槽位数
        uint64_t lastHeartbeatMs;       ///< 最后心跳时间
    };

    void RefreshWorkerOnlineLocked(uint64_t heartbeatTimeoutMs);  ///< 刷新在线状态（需持锁）
    WorkerSnapshot ToWorkerSnapshotLocked(const WorkerRecord& worker) const;  ///< 转为快照（需持锁）

    std::function<uint64_t()> m_nowMsProvider;  ///< 当前时间回调
    mutable std::shared_mutex m_rwMutex;        ///< 读写锁
    std::unordered_map<std::string, WorkerRecord> m_workerMap;  ///< Worker 映射
};

}  // namespace dcp

#endif  // DCP_MANAGER_STORE_WORKER_STORE_H
