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

#include <cstdint>
#include <memory>
#include <string>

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
        std::string managerAddress;     ///< Manager 地址
        std::string workerEndpoint;     ///< Worker endpoint（唯一标识，格式：IP:PORT）
        std::string workerVersion;      ///< Worker 版本
        uint32_t idleSleepMs;          ///< 空轮询休眠毫秒
        uint32_t maxConcurrency;       ///< 最大并发任务数
        std::string outputDir;         ///< Bellhop 输出目录
        uint32_t stopTimeoutMs;        ///< 停止时等待任务完成的超时时间（毫秒）
        
        Options()
            : managerAddress("127.0.0.1:8710"),
              workerEndpoint("127.0.0.1:8720"),
              workerVersion("v1"),
              idleSleepMs(500),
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
    bool m_started;                      ///< worker 是否已启动
    std::string m_managerAddress;        ///< manager southbound 地址
    std::string m_workerEndpoint;        ///< worker 自身 endpoint（唯一标识）
    std::string m_workerVersion;         ///< worker 版本号
    uint32_t m_idleSleepMs;              ///< 空轮询休眠毫秒，避免忙等
    uint32_t m_heartbeatIntervalSec;     ///< 心跳周期（注册返回）
    uint32_t m_maxConcurrency;           ///< 最大并发任务数
    uint32_t m_stopTimeoutMs;            ///< 停止时等待任务完成的超时时间

    BellhopAdapter m_bellhopAdapter;                         ///< Bellhop 执行适配层
    BrpcSchedulerClient m_schedulerClient;                   ///< southbound RPC 客户端
    std::unique_ptr<WorkerRuntime> m_workerRuntime;          ///< worker 执行运行时
    std::unique_ptr<brpc::Server> m_rpcServer;               ///< RPC Server（用于接收Manager调用）
    std::unique_ptr<WorkerServiceImpl> m_workerService;      ///< RPC 服务实现
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_APP_H
