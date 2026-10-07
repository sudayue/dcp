/**
 * @file WorkerApp.h
 * @brief Worker 进程应用层封装头文件
 *
 * 本文件定义了 WorkerApp 类，负责管理 Worker 生命周期，
 * 驱动注册、接收插件自注册、执行、上报循环。
 *
 * @section worker_app_design 设计原理
 *
 * WorkerApp 采用 RAII 模式管理资源：
 * - 构造时创建各组件实例（不触发网络请求）
 * - Start() 连接 Master、启动 RPC Server、注册 Worker
 * - RunUntilAskedToQuit() 阻塞等待退出信号
 * - Stop() 优雅停止各组件
 * - 析构时自动调用 Stop()
 *
 * @section worker_app_lifecycle 生命周期
 *
 * 1. 构造：初始化配置并创建本地 Plugin/Task 组件
 * 2. Start()：启动固定 RPC endpoint，构造 MasterSession 并向 Master 注册
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止入口和生产者，并 join 控制面上报组件
 *
 * @see dcp::PluginService
 * @see dcp::MasterSession
 * @see dcp::TaskService
 */

#ifndef DCP_WORKER_APP_WORKER_APP_H
#define DCP_WORKER_APP_WORKER_APP_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/task/TaskTypes.h"
#include "plugin/PluginConstants.h"
#include "rpc/node/MasterSessionOptions.h"

namespace dcp {

inline constexpr const char* kDefaultWorkerMasterControlAddress = "127.0.0.1:8711";
inline constexpr const char* kDefaultWorkerEndpoint = "127.0.0.1:8720";
inline constexpr int kDefaultWorkerMaxConcurrency = 4;

/// Plugin 执行 RPC Channel 策略
struct PluginChannelPoolOptions
{
    int connectTimeoutMs = 3000;
    int rpcTimeoutMs = 120000;
    std::chrono::milliseconds probeTimeout{3000};
};

/**
 * @class WorkerApp
 * @brief Worker 进程应用层封装
 *
 * 管理 Worker 生命周期，驱动注册、接收插件自注册、执行、上报循环。
 * 是 Worker 进程的顶层管理类。
 *
 * @section worker_app_config 配置优先级
 *
 * 配置参数优先级（从高到低）：
 * 1. 显式入参（Options 结构体，由 main() 从 YAML 加载）
 * 2. YAML 配置文件 (config/dcp.yaml)
 * 3. 结构体代码默认值
 */
class WorkerApp
{
public:
    enum class State
    {
        kCreated,
        kStarting,
        kRunning,
        kStopping,
        kStopped,
        kFailed,
    };

    enum class StartStage
    {
        kMasterSession,
        kPluginExpiryMonitor,
        kTaskService,
    };

    /**
     * @struct Options
     * @brief Worker 应用配置选项
     *
     * 封装所有可配置参数，支持通过代码或配置文件设置。
     */
    struct Options
    {
        std::string masterControlAddress;  ///< Master 南向地址，格式 "ip:port"，默认 "127.0.0.1:8711"
        std::string workerEndpoint;  ///< Worker 自身 endpoint（唯一标识），格式 "ip:port"，默认 "127.0.0.1:8720"
        std::size_t maxInputBytes = 16 * 1024 * 1024;         ///< Worker 接收与发布广告共用的输入上限
        int maxConcurrency = kDefaultWorkerMaxConcurrency;    ///< 最大并发作业数
        std::vector<std::string> allowedPluginEndpointHosts;  ///< 允许反连的插件主机或 DNS 后缀
        std::int64_t pluginHeartbeatTimeoutMs = kDefaultPluginHeartbeatTimeoutMs;  ///< 插件心跳超时（ms）
        MasterSessionPolicy masterSession;                                         ///< Master 控制面会话策略
        PluginChannelPoolOptions pluginChannel;                                    ///< Plugin 执行 RPC Channel 策略
        std::function<bool(StartStage)> failStartStage;                            ///< 测试启动故障注入

        /**
         * @brief 默认构造函数
         *
         * 使用生产默认值初始化所有可配置项。
         * Plugin 进程由部署系统独立启动并主动注册，Worker 不持有其安装路径。
         */
        Options()
            : masterControlAddress(kDefaultWorkerMasterControlAddress)
            , workerEndpoint(kDefaultWorkerEndpoint)
            , maxConcurrency(kDefaultWorkerMaxConcurrency)
        {
        }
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
     * @brief 析构函数
     *
     * 兜底调用 Stop()，确保异常退出时也能完整释放 Worker 资源。
     * Stop() 本身幂等，显式调用后析构函数再调为安全空操作。
     */
    ~WorkerApp();
    WorkerApp(const WorkerApp&) = delete;
    WorkerApp& operator=(const WorkerApp&) = delete;

    /**
     * @brief 启动 Worker 并完成注册
     *
     * 执行流程：
     * 1. 幂等检查：避免重复初始化
     * 2. 校验 Master 与 Worker 均为可连接的固定 endpoint
     * 3. 启动 Worker RPC Server
     * 4. 构造 MasterSession 并向 Master 注册 Worker
     * 5. 启动上报 bthread、插件目录服务与任务服务，最后开放 Task RPC
     *
     * Plugin 集合变化回调在服务构造期固定接线，转发目标为 MasterSession 原子指针；
     * 会话构造前的通知被安全丢弃，注册成功后会完整上报当前 Plugin 集合。
     *
     * @return true 启动成功或已在运行，false 启动失败、已停止或与停止并发
     */
    bool Start();

    /**
     * @brief 主循环
     *
     * 阻塞运行直到收到退出信号（通过 brpc::IsAskedToQuit() 检测）。
     *
     * @note 必须先调用 Start() 成功后才可调用此方法
     * @see Stop()
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止 Worker 并释放资源
     *
     * 关闭任务准入和监听，排空任务与 RPC，停止 MasterSession 后断开通知并释放目录服务。
     *
     * @note 可重复调用（幂等操作）
     * @see RunUntilAskedToQuit()
     */
    void Stop();

    /** @brief 在线程安全的生命周期锁下读取应用状态 */
    State GetState() const;

    /**
     * @brief 当前缓存的 Plugin Channel 条目数
     *
     * 供运维观测与“目录移除后缓存收敛”断言使用：实例替换、心跳过期与显式移除均经
     * 统一的 removedCallback 清理缓存，因此正常收敛时该值应回到在线实例量附近，
     * 而不随滚动重启轮次单调增长。
     */
    std::size_t PluginChannelCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

/** @brief 校验应用数值选项；endpoint 仍由 Start 校验，无效数值抛出 std::invalid_argument。 */
void ValidateWorkerAppOptions(const WorkerApp::Options& options);

}  // namespace dcp

#endif  // DCP_WORKER_APP_WORKER_APP_H
