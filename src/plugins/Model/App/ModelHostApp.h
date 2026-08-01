/**
 * @file ModelHostApp.h
 * @brief ModelHost 插件进程生命周期管理
 *
 * 封装 ModelExecutor 加载、PluginRuntime 服务、brpc Server 和 Worker 自注册，
 * 将原 ModelHostMain.cpp 中的流程收敛为 App 类。
 */

#ifndef DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H
#define DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H

#include <memory>
#include <string>

namespace dcp {

/**
 * @brief ModelHost 进程启动配置
 */
struct ModelHostAppOptions
{
    std::string modelDir;            ///< 算法包目录（含 model_info.json）
    std::string pluginDbPath;        ///< 插件权威数据库路径
    std::string listenEndpoint;      ///< RPC 监听地址（如 0.0.0.0:8721 或 :0）
    std::string registerTo;          ///< Worker 注册目标地址（空则不注册）
    std::string advertiseEndpoint;   ///< 对外广播地址（空则使用实际监听地址）
};

/**
 * @class ModelHostApp
 * @brief ModelHost 插件进程生命周期管理器
 *
 * 管理 ModelHost 进程的完整生命周期：
 * - 加载 ModelExecutor
 * - 创建 PluginRuntime 并启动 brpc Server
 * - 可选自注册到 Worker
 */
class ModelHostApp
{
public:
    explicit ModelHostApp(const ModelHostAppOptions& options);
    ~ModelHostApp();

    ModelHostApp(const ModelHostApp&) = delete;
    ModelHostApp& operator=(const ModelHostApp&) = delete;

    /**
     * @brief 启动 ModelHost 服务
     * @return true 启动成功，false 启动失败
     */
    bool Start();

    /**
     * @brief 阻塞运行直到收到退出信号
     */
    void RunUntilAskedToQuit();

    /**
     * @brief 停止服务并释放资源
     */
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H
