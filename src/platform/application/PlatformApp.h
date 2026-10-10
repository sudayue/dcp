/** @file PlatformApp.h
 * @brief 统一节点组合根，直接装配控制与执行能力，不组合旧进程 App。
 */
#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_APP_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_APP_H

#include <memory>
#include <string>
#include <vector>

#include "PlatformOptions.h"
#include "contracts/ExecutionContract.h"

namespace dcp {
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
    /** @brief combined 本地执行不经过节点间 loopback RPC；返回实际本地派发数。 */
    std::uint64_t LocalDispatchCount() const;
    bool IsNodeRegistered(const std::string& endpoint) const;
    std::size_t PluginChannelCount() const;
    /** @brief 执行节点仍保留的准确scope与实际退出事实，供运维读取。 */
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;

private:
    friend class PlatformAppTestPeer;
    // 集成测试通过内部借用制造实际客户端尾部，不向正式配置增加任意注入端口。
    TaskInvocationClient& ChildProxy();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_PLATFORM_APP_H
