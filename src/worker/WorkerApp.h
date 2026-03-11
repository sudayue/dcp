/**
 * @file WorkerApp.h
 * @brief Worker 进程应用层封装头文件
 *
 * 本文件定义了 WorkerApp 类，负责管理 Worker 生命周期，
 * 驱动注册、心跳、拉取、执行、上报循环。
 *
 * @see dcp::WorkerRuntime
 * @see dcp::BrpcSchedulerClient
 * @see dcp::BellhopAdapter
 */

#ifndef DCP_WORKER_WORKER_APP_H
#define DCP_WORKER_WORKER_APP_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "bthread/bthread.h"
#include "bthread/unstable.h"

#include "adapter/BellhopAdapter.h"
#include "runtime/BrpcSchedulerClient.h"
#include "runtime/WorkerRuntime.h"
#include "service/WorkerServiceImpl.h"

namespace dcp {

/**
 * @class WorkerApp
 * @brief Worker 进程应用层封装
 *
 * 职责：管理 worker 生命周期，驱动注册、心跳、拉取、执行、上报循环。
 *
 * 配置参数优先级（从高到低）：
 * 1. 显式入参
 * 2. 命令行参数 / 环境变量
 * 3. YAML 配置文件
 * 4. 默认值
 */
class WorkerApp {
public:
    /**
     * @brief 应用配置选项
     */
    struct Options {
        std::string managerAddress;
        std::string workerEndpoint;
        std::string workerVersion;
        uint32_t maxConcurrency;
        std::string outputDir;
        uint32_t stopTimeoutMs;
        
        Options()
            : managerAddress("127.0.0.1:8710"),
              workerEndpoint("127.0.0.1:8720"),
              workerVersion("v1"),
              maxConcurrency(4),
              outputDir("./outputs"),
              stopTimeoutMs(5000) {}
    };
    
    /**
     * @brief 构造函数（使用 Options）
     * @param options 配置选项
     */
    explicit WorkerApp(const Options& options);
    
    /**
     * @brief 构造函数（简化版）
     * @param managerAddress Manager southbound 地址，如 "127.0.0.1:8710"
     * @param workerEndpoint Worker 自身 endpoint（唯一标识，格式：IP:PORT）
     * @param workerVersion Worker 版本号
     */
    WorkerApp(
        const std::string& managerAddress = "",
        const std::string& workerEndpoint = "",
        const std::string& workerVersion = "");

    /**
     * @brief 启动 Worker 并完成首次注册/心跳
     * @return 状态字符串
     *   - "OK": 启动成功或重复启动
     *   - "INIT_SCHEDULER_CLIENT_FAILED": 初始化 southbound 客户端失败
     *   - "REGISTER_FAILED": 注册 worker 失败
     *   - "HEARTBEAT_FAILED": 首次心跳失败
     *   - "START_RPC_SERVER_FAILED": 启动 RPC Server 失败
     */
    std::string Start();

    /**
     * @brief 主循环：周期心跳 + 周期拉取任务
     *
     * 阻塞运行直到收到退出信号（通过 brpc::IsAskedToQuit() 检测）。
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止循环并释放运行时对象
     * @note 可重复调用
     */
    void Stop();

private:
    void ScheduleHeartbeat();
    static void OnHeartbeatTimer(void* arg);
    void DoHeartbeat();

    std::atomic<bool> m_started{false};
    std::string m_managerAddress;
    std::string m_workerEndpoint;
    std::string m_workerVersion;
    uint32_t m_heartbeatIntervalSec;
    uint32_t m_maxConcurrency;
    uint32_t m_stopTimeoutMs;

    BellhopAdapter m_bellhopAdapter;
    BrpcSchedulerClient m_schedulerClient;
    std::unique_ptr<WorkerRuntime> m_workerRuntime;
    std::unique_ptr<brpc::Server> m_rpcServer;
    std::unique_ptr<WorkerServiceImpl> m_workerService;
    bthread_timer_t m_heartbeatTimerId{0};
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_APP_H
