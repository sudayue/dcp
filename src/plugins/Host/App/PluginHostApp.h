/**
 * @file PluginHostApp.h
 * @brief PluginHost（框架插件宿主）进程生命周期管理
 *
 * 封装 HostExecutor 加载、PluginRuntime 服务、brpc Server 和 Worker 自注册，
 * 将原 PluginHostMain.cpp 中的流程收敛为 App 类。
 */

#ifndef DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H
#define DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H

#include <memory>
#include <string>

namespace dcp {

/**
 * @brief PluginHost 进程启动配置
 */
struct PluginHostAppOptions
{
    std::string listenEndpoint;      ///< 监听地址（如 0.0.0.0:8721）
    int startupNotifyFd = -1;        ///< 启动通知管道写端 fd（-1 表示不需要通知）
    std::string pluginDir;           ///< 插件包根目录（含 plugin.yaml）
    std::string pluginDbPath;        ///< 插件权威数据库路径
    std::string workerEndpoint;      ///< Worker 注册目标地址（空则不注册）
};

/**
 * @class PluginHostApp
 * @brief PluginHost 插件进程生命周期管理器
 *
 * 管理 PluginHost 进程的完整生命周期：
 * - 加载 HostExecutor（plugin.yaml 解析 + 身份解析 + dlopen + IPlugin 初始化）
 * - 创建 PluginRuntime 并启动 brpc Server
 * - 可选自注册到 Worker
 */
class PluginHostApp
{
public:
    explicit PluginHostApp(const PluginHostAppOptions& options);
    ~PluginHostApp();

    PluginHostApp(const PluginHostApp&) = delete;
    PluginHostApp& operator=(const PluginHostApp&) = delete;

    /**
     * @brief 启动 PluginHost 服务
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

#endif  // DCP_PLUGINS_HOST_APP_PLUGIN_HOST_APP_H
