/** @file PlatformApp.h
 * @brief 统一节点组合根，直接装配控制与执行能力，不组合旧进程 App。
 */
#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_APP_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_APP_H

#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "PlatformOptions.h"
#include "contracts/ExecutionState.h"

namespace dcp {
class PlatformGeneration;
class TaskInvocationClient;

/** @brief 串行生命周期和失败回滚；整代资源及跨能力排空由内部 PlatformGeneration 维护。
 * 关闭入口后先排空借用，再逆序释放组件；停止失败时继续持有同一代资源。
 */
class PlatformApp final
{
public:
    explicit PlatformApp(PlatformOptions options = {});
    ~PlatformApp();
    PlatformApp(const PlatformApp&) = delete;
    PlatformApp& operator=(const PlatformApp&) = delete;
    /** @brief 并发调用共享同次启动结果；完成发布后才向调用者写入诊断。 */
    bool Start(std::string& error);
    /** @brief 启动失败记录诊断；需要处理具体原因时使用拥有 error 的重载。 */
    bool Start();
    /** @brief 撤销新任务准入及 HTTP 就绪，保留控制/注册 RPC 到 Stop 排空。
     * Close 后 Start 返回失败；必须先 Stop 排空再启动新一代。
     */
    void Close();
    /** @brief 关闭准入并等待真实排空；失败保留组件与状态监听并拒绝重启，可以稍后重试。
     * 禁止从完成回调或排空观察点等待自身；析构前必须排空，无法排空时失败退出保障阻止提前销毁。
     */
    bool Stop();
    bool RunUntilAskedToQuit();
    bool IsRunning() const;
    std::string InstanceId() const;
    bool IsNodeRegistered(const std::string& endpoint) const;
    std::size_t PluginChannelCount() const;
    /** @brief 执行节点仍保留的准确scope与实际退出事实，供运维读取。 */
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    /** @brief 消费本机受管进程退出通知，排空期间仍可接收。 */
    bool ConfirmPluginExit(std::string_view instanceId);

private:
    friend class PlatformAppTestPeer;
    // 集成测试通过内部借用制造实际客户端尾部，不向正式配置增加任意注入端口。
    TaskInvocationClient& ChildProxy();

    struct StartAttempt
    {
        bool ReadResult(std::string& error);
        std::exception_ptr failure;
        bool rollbackIncomplete = false;
        std::once_flag diagnosticReady;
        std::string diagnostic;
    };
    struct StopAttempt
    {
        bool completed = false;
        bool clean = false;
    };

    PlatformOptions m_options;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_stopping = false;
    bool m_admissionsClosed = false;  ///< 生命周期锁下的独立准入事实，关闭不代表整代已经排空。
    bool m_closePending = false;      ///< Close 的锁外借用结束前，Stop 不得转移整代所有权。
    std::shared_ptr<StartAttempt> m_startAttempt;  ///< 非空表示启动尚未完成。
    std::shared_ptr<StopAttempt> m_stopAttempt;
    std::unique_ptr<PlatformGeneration> m_runtime;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_PLATFORM_APP_H
