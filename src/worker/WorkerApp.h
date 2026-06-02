/**
 * @file WorkerApp.h
 * @brief Worker 进程应用层封装头文件
 *
 * 本文件定义了 WorkerApp 类，负责管理 Worker 生命周期，
 * 驱动注册、拉取、执行、上报循环。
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
 * 1. 构造：初始化配置，创建 PluginRuntimeManager、WorkerSchedulerClient
 * 2. Start()：加载插件目录，拉起插件进程，连接 Master，注册 Worker，启动 RPC Server
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：注销 Worker，停止 RPC Server
 *
 * @see dcp::WorkerSchedulerClient
 * @see dcp::PluginRuntime
 */

#ifndef DCP_WORKER_WORKER_APP_H
#define DCP_WORKER_WORKER_APP_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "PluginRuntimeManager.h"
#include "runtime/WorkerSchedulerClient.h"
#include "service/WorkerServiceImpl.h"

namespace dcp {

/**
 * @class WorkerApp
 * @brief Worker 进程应用层封装
 *
 * 管理 Worker 生命周期，驱动注册、拉取、执行、上报循环。
 * 是 Worker 进程的顶层管理类。
 *
 * @section worker_app_config 配置优先级
 *
 * 配置参数优先级（从高到低）：
 * 1. 显式入参（Options 结构体，由 main() 从 YAML 加载）
 * 2. YAML 配置文件 (config/dcp.yaml)
 * 3. 结构体代码默认值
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
        std::string masterAddress;      ///< Master 南向地址，格式 "ip:port"，默认 "127.0.0.1:8710"
        std::string workerEndpoint;     ///< Worker 自身 endpoint（唯一标识），格式 "ip:port"，默认 "127.0.0.1:8720"
        std::string pluginDir;          ///< 算法插件目录，默认 "./plugins"
        std::string pluginZipDir;       ///< ZIP 插件包存放目录，默认 "./plugin_zips"
        std::string pluginHostPath;     ///< PluginHost 可执行文件路径（library 模式插件需要）
        std::string genericPluginPath;  ///< 通用 wrapper .so 路径（ZIP 解压用），默认 "./lib/libdcp_generic_plugin.so"
        int maxConcurrency = 4;         ///< 最大并发作业数，默认 4

        /**
         * @brief 默认构造函数
         *
         * 使用生产默认值初始化所有配置项。
         */
        Options()
            : masterAddress("127.0.0.1:8710"),
              workerEndpoint("127.0.0.1:8720"),
              pluginDir("./plugins"),
              pluginZipDir("./plugin_zips"),
              genericPluginPath("./lib/libdcp_generic_plugin.so"),
              maxConcurrency(4) {}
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
     * @brief 启动 Worker 并完成注册
     *
     * 执行流程：
     * 1. 幂等检查：避免重复初始化
     * 2. 建立到 Master 的 RPC 连接
     * 3. 注册 Worker
     * 4. 启动 RPC Server
     *
     * @return true 启动成功或重复启动，false 启动失败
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
     * 按顺序停止各组件：
     * 1. 向 Master 注销 Worker
     * 2. 停止 RPC Server
     *
     * @note 可重复调用（幂等操作）
     * @see RunUntilAskedToQuit()
     */
    void Stop();

private:
    std::atomic<bool> m_started{false};              ///< 启动状态标志
    std::string m_masterAddress;                     ///< Master 地址
    std::string m_workerEndpoint;                    ///< Worker endpoint
    std::string m_pluginDir;                         ///< 算法插件目录
    std::string m_pluginZipDir;                      ///< ZIP 插件包存放目录
    std::string m_genericPluginPath;                 ///< 通用 wrapper .so 路径
    int m_maxConcurrency = 4;                        ///< 最大并发作业数

    PluginRuntimeManager m_pluginRuntime;            ///< 算法插件运行时管理器
    WorkerSchedulerClient m_schedulerClient;         ///< 调度客户端（内联创建）
    std::unique_ptr<brpc::Server> m_rpcServer;        ///< RPC 服务器（拥有）
    std::unique_ptr<WorkerServiceImpl> m_workerService; ///< RPC 服务实现（拥有）
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_APP_H
