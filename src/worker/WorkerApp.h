/**
 * @file WorkerApp.h
 * @brief Worker 进程应用层封装头文件
 *
 * 本文件定义了 WorkerApp 类，负责管理 Worker 生命周期，
 * 驱动注册、心跳、拉取、执行、上报循环。
 *
 * @section worker_app_design 设计原理
 *
 * WorkerApp 采用 RAII 模式管理资源：
 * - 构造时创建各组件实例（不触发网络请求）
 * - Start() 注册 Worker 并启动 RPC Server
 * - RunUntilAskedToQuit() 阻塞等待退出信号
 * - Stop() 优雅停止各组件
 * - 析构时自动调用 Stop()
 *
 * @section worker_app_lifecycle 生命周期
 *
 * 1. 构造：初始化配置，创建 BellhopAdapter、BrpcSchedulerClient
 * 2. Start()：连接 Master，注册 Worker，启动 RPC Server
 * 3. RunUntilAskedToQuit()：周期性发送心跳
 * 4. Stop()：注销 Worker，停止 RPC Server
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
 * 管理 Worker 生命周期，驱动注册、心跳、拉取、执行、上报循环。
 * 是 Worker 进程的顶层管理类。
 *
 * @section worker_app_config 配置优先级
 *
 * 配置参数优先级（从高到低）：
 * 1. 显式入参（Options 结构体）
 * 2. 命令行 GFlags
 * 3. flagfile 配置文件 (config/worker.conf)
 * 4. 代码默认值
 */
class WorkerApp {
public:
    /**
     * @struct Options
     * @brief Worker 应用配置选项
     *
     * 封装所有可配置参数，支持通过代码或配置文件设置。
     */
    struct Options {
        std::string masterAddress;    ///< Master 南向地址，格式 "ip:port"，默认 "127.0.0.1:8710"
        std::string workerEndpoint;   ///< Worker 自身 endpoint（唯一标识），格式 "ip:port"，默认 "127.0.0.1:8720"
        std::string workerVersion;    ///< Worker 版本号，默认 "v1"
        std::string outputDir;        ///< 结果文件输出目录，默认 "./outputs"
        std::string loggingLevel;     ///< 日志级别，默认 "INFO"
        std::string loggingDir;       ///< 日志输出目录，默认 "./logs"
        uint32_t stopTimeoutMs;       ///< 停止超时时间（毫秒），默认 5000

        /**
         * @brief 默认构造函数
         *
         * 使用生产默认值初始化所有配置项。
         */
        Options()
            : masterAddress("127.0.0.1:8710"),
              workerEndpoint("127.0.0.1:8720"),
              workerVersion("v1"),
              outputDir("./outputs"),
              loggingLevel("INFO"),
              loggingDir("./logs"),
              stopTimeoutMs(5000) {}
    };
    
    /**
     * @brief 构造函数（使用 Options）
     *
     * 构造阶段仅做配置解析，不触发网络请求。
     * 这样单测可按需控制 Start()/RunUntilAskedToQuit() 调用时机。
     *
     * @param options 配置选项
     */
    explicit WorkerApp(const Options& options);

    /**
     * @brief 构造函数（简化版）
     *
     * 使用简化的参数列表创建 WorkerApp 实例。
     * 其他参数使用默认值。
     *
     * @param masterAddress Master 南向地址，如 "127.0.0.1:8710"
     * @param workerEndpoint Worker 自身 endpoint（唯一标识，格式：IP:PORT）
     * @param workerVersion Worker 版本号
     */
    WorkerApp(
        const std::string& masterAddress = "",
        const std::string& workerEndpoint = "",
        const std::string& workerVersion = "");

    /**
     * @brief 启动 Worker 并完成首次注册/心跳
     *
     * 执行流程：
     * 1. 幂等检查：避免重复初始化
     * 2. 建立到 Master 的 RPC 连接
     * 3. 创建 WorkerRuntime
     * 4. 注册 Worker
     * 5. 发送首次心跳
     * 6. 启动 RPC Server
     *
     * @return 状态字符串
     *   - "OK": 启动成功或重复启动
     *   - "INIT_SCHEDULER_CLIENT_FAILED": 初始化调度客户端失败
     *   - "REGISTER_FAILED": 注册 Worker 失败
     *   - "HEARTBEAT_FAILED": 首次心跳失败
     *   - "ADD_SERVICE_FAILED": 添加服务失败
     *   - "START_RPC_SERVER_FAILED": 启动 RPC Server 失败
     */
    std::string Start();

    /**
     * @brief 主循环：周期心跳
     *
     * 阻塞运行直到收到退出信号（通过 brpc::IsAskedToQuit() 检测）。
     * 内部启动心跳定时器，周期性向 Master 发送心跳。
     *
     * @note 必须先调用 Start() 成功后才可调用此方法
     * @see Stop()
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止 Worker 并释放资源
     *
     * 按顺序停止各组件：
     * 1. 停止心跳定时器
     * 2. 向 Master 注销 Worker
     * 3. 停止 RPC Server
     * 4. 销毁 WorkerRuntime
     *
     * @note 可重复调用（幂等操作）
     * @see RunUntilAskedToQuit()
     */
    void Stop();

private:
    /**
     * @brief 调度下一次心跳
     *
     * 使用 bthread_timer_add 设置心跳定时器。
     */
    void ScheduleHeartbeat();

    /**
     * @brief 心跳定时器回调包装函数
     *
     * 静态函数，用于 bthread_timer_add 回调。
     *
     * @param arg WorkerApp 实例指针
     */
    static void OnHeartbeatTimer(void* arg);

    /**
     * @brief 执行心跳发送
     *
     * 向 Master 发送心跳，如果收到 kNotFound 错误则自动重新注册。
     */
    void DoHeartbeat();

    std::atomic<bool> m_started{false};              ///< 启动状态标志
    std::string m_masterAddress;                      ///< Master 地址
    std::string m_workerEndpoint;                     ///< Worker endpoint
    std::string m_workerVersion;                      ///< Worker 版本号
    uint32_t m_heartbeatIntervalSec;                  ///< 心跳间隔（秒）
    uint32_t m_stopTimeoutMs;                         ///< 停止超时（毫秒）

    BellhopAdapter m_bellhopAdapter;                  ///< Bellhop 算法适配器（内联创建）
    BrpcSchedulerClient m_schedulerClient;            ///< 调度客户端（内联创建）
    std::unique_ptr<WorkerRuntime> m_workerRuntime;   ///< Worker 运行时（拥有）
    std::unique_ptr<brpc::Server> m_rpcServer;        ///< RPC 服务器（拥有）
    std::unique_ptr<WorkerServiceImpl> m_workerService; ///< RPC 服务实现（拥有）
    bthread_timer_t m_heartbeatTimerId{0};            ///< 心跳定时器 ID
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_APP_H
