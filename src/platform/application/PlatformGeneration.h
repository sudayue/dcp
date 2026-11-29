#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_GENERATION_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_GENERATION_H

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "PlatformOptions.h"
#include "contracts/ExecutionState.h"
#include "projection/NodeProjection.h"
#include "projection/RuntimeDb.h"

namespace brpc {
class Server;
}
namespace dcp {
class ControlRuntime;
class PlatformExecutionRuntime;
class TaskInvocationClient;
namespace storage {
class FileStore;
}

/** @brief 拥有 Platform 一次启动所使用的全部角色资源，并负责它们的绑定、启动和安全收尾。
 * “一代”从创建本对象开始，到所有执行和通信借用结束后销毁本对象为止；重新启动须创建新对象及新实例身份。
 * control 只包含控制能力，execution 只包含执行能力，combined 同时拥有两者并在进程内连接它们。
 * 本类维护跨能力的操作顺序；各能力内部的业务状态、锁和线程仍由 ControlRuntime/PlatformExecutionRuntime 管理。
 *
 * options 借用 PlatformApp 的配置，须存活至本对象析构。Prepare 完成全部绑定后才允许启动服务或监听。
 * Start 异常后仍须调用 Drain；Drain 返回 false 时资源可能仍被使用，App 必须保留本对象并拒绝重启。
 * App 串行协调 Start、CloseAdmissions 和每次 Drain 调用；收尾线程可在 Drain 超期返回后继续使用本对象。
 * 完成回调可能在关闭或排空期间执行，App 不在持有生命周期锁时调用这些操作。
 */
class PlatformGeneration final
{
public:
    /** @brief 生成本代业务身份，创建投影与 RPC Server；此时不构造角色能力、不开放监听。
     * @param options App 持有的稳定配置，本对象只借用，不延长其生命周期。
     */
    explicit PlatformGeneration(const PlatformOptions& options);
    /** @brief 成功排空后回收收尾线程和整代资源；已创建收尾线程却未完成时终止进程，防止借用悬空。 */
    ~PlatformGeneration();
    PlatformGeneration(const PlatformGeneration&) = delete;
    PlatformGeneration& operator=(const PlatformGeneration&) = delete;
    /** @brief 仅在新代调用一次，先完整装配角色，再按依赖启动服务、RPC、登记会话和 HTTP。
     * @throws std::exception 构造、绑定、服务注册、监听或启动阶段失败；已建立资源仍由本对象保有。
     * 调用者须在异常后执行 Drain，不能直接重试 Start 或销毁尚未排空的本对象。
     */
    void Start();
    /** @brief 拒绝新的 HTTP/Job 和本机执行请求，撤销 ready；保留报告、查询、取消和既有通信借用。
     * 不执行完整停止；任务树、子调用代理及真实执行尾部由后续 Drain 收尾。
     */
    void CloseAdmissions();
    /** @brief 启动或观察本代收尾，在首次停止的绝对期限内等待其结果。
     * @return true 表示角色服务、真实执行及通信尾部均已排空，可以销毁本代；false 表示必须继续保留资源。
     * 等待超期本身不取消线程或销毁本代，线程仍可继续关闭监听和排空资源。
     * 后续调用观察原线程，或重试已结束但未排空的收尾。
     * 所有尝试共用首次期限，不因重试补充预算；不能从需要本次排空的完成回调内调用本方法。
     */
    bool Drain();
    /** @brief 本代进程实例身份，重启后改变；返回的引用只在本对象存活期间有效。 */
    const std::string& InstanceId() const noexcept;
    /** @brief 查询 endpoint 是否在本代控制目录中登记；没有控制能力时返回 false。 */
    bool IsNodeRegistered(const std::string& endpoint) const;
    /** @brief 执行能力当前缓存的插件控制通道数；没有执行能力时返回 0。 */
    std::size_t PluginChannelCount() const;
    /** @brief 取得本机执行状态快照；没有执行能力时返回空集合。 */
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    /** @brief 向本代执行能力交付本机插件进程退出证明。 */
    bool ConfirmPluginExit(std::string_view instanceId);
    /** @brief 借用 execution 角色的远端子调用代理，不转移所有权。
     * @throws std::logic_error 角色尚未建立，或当前角色没有远端子调用代理（control/combined）。
     * 返回对象只在本代被 App 保有期间有效，调用者的使用须纳入 App 生命周期协调。
     */
    TaskInvocationClient& ChildProxy();

private:
    // combined 的成员在实现文件中定义，避免在本头暴露具体服务和 protobuf 适配器。
    struct CombinedRuntime;
    /** @brief 构造载荷存储及完整角色、绑定控制端口，再注册 RPC；不启动线程或监听。 */
    void Prepare();
    /** @brief control：控制后台服务 → RPC → HTTP → 控制 ready，无本机执行登记。 */
    void StartRole(ControlRuntime& control);
    /** @brief execution：插件/执行服务 → RPC → 执行 ready → 向远端 control 登记，无 HTTP。 */
    void StartRole(PlatformExecutionRuntime& execution);
    /** @brief combined：先启动执行和控制服务，再开放 RPC、本地登记，最后开放 HTTP 及控制 ready。 */
    void StartRole(CombinedRuntime& combined);
    /** @brief 启动唯一内部 RPC 监听；仅在 Server::Start 成功后记录停止责任。 */
    void StartRpc();
    /** @brief 若 RPC 已启动则 Stop/Join，随后清除停止责任；角色排空函数决定何时允许调用。 */
    void StopRpc();
    /** @brief 在既有启动边界执行测试故障注入；命中时抛异常，由 App 走正式回滚路径。 */
    void CheckStartStage(PlatformStartStage stage) const;
    /** @brief 收尾线程的入口；按完整角色选择排空路径，尚未构造角色时没有服务需要排空。 */
    bool DrainUntil(std::chrono::steady_clock::time_point deadline);
    /** @brief control：关闭任务树/准入 → 排空 Job 和任务借用 → RPC/HTTP 尾部 → 节点及投影。 */
    bool DrainRole(ControlRuntime& control, std::chrono::steady_clock::time_point deadline);
    /** @brief execution：关闭调用/准入 → 真实执行及报告确认 → RPC → 代理尾部 → 会话及插件目录。 */
    bool DrainRole(PlatformExecutionRuntime& execution, std::chrono::steady_clock::time_point deadline);
    /** @brief combined：排空 Job、本机执行及控制任务后，才关闭 RPC/HTTP 并停止执行、控制服务。 */
    bool DrainRole(CombinedRuntime& combined, std::chrono::steady_clock::time_point deadline);
    /** @brief 从 control/combined 借用控制能力；尚未构造或角色不包含它时返回 nullptr。
     * 仅供查询入口处理能力缺失，生命周期不通过此指针选择操作顺序。
     */
    ControlRuntime* FindControl() const;
    /** @brief 从 execution/combined 借用执行能力；尚未构造或角色不包含它时返回 nullptr。 */
    PlatformExecutionRuntime* FindExecution() const;
    // 只表示本代收尾工作的状态，不表示 Job 终态或算法是否已退出；迁移由 m_drainMutex 保护。
    enum class DrainState
    {
        /// 尚未创建收尾线程，或已回收上一次失败尝试，允许启动下一次尝试。
        kIdle,
        /// 收尾线程仍在执行；调用者等待超期不会改变此状态。
        kPending,
        /// 收尾路径已返回失败或抛异常；下次调用先 join 旧线程，再复核未排空事实。
        kIncomplete,
        /// 收尾成功，允许销毁本代；析构仍须 join，确保线程本身也已经返回。
        kComplete
    };

    const PlatformOptions& m_options;  ///< 借用 App 配置，不拥有其存储。
    const std::string m_instanceId;    ///< 同代所有能力共用的身份，不使用 endpoint 代替实例身份。
    std::shared_ptr<storage::FileStore> m_files;  ///< 载荷缓存及 HTTP 统计端口共享，晚于角色能力析构。
    std::shared_ptr<storage::FileStore> m_resultFiles;  ///< 最终结果冷缓存独立拥有目录与配额。
    // monostate 仅表示尚未构造完整角色；其余分支始终持有非空 unique_ptr，运行中不切换角色。
    // unique_ptr 保持角色地址稳定，RPC 和本地端口可持续借用；combined 内部按共享 RPC → 控制 → 执行析构。
    std::variant<
        std::monostate, std::unique_ptr<ControlRuntime>, std::unique_ptr<PlatformExecutionRuntime>,
        std::unique_ptr<CombinedRuntime>>
        m_role;
    RuntimeDb m_database;
    NodeProjection m_projection;
    // 成员逆序析构：Server → 投影线程/连接 → 角色 → 载荷；角色通知源在 Drain 中先停止。
    std::unique_ptr<brpc::Server> m_rpc;
    // 仅表示 RPC Server::Start 成功，即使整代后续启动失败，也必须履行 Stop/Join 责任。
    bool m_rpcStarted = false;
    // 此锁只协调收尾状态、期限及等待，不覆盖角色内部业务；阻塞排空在工作线程中且在锁外执行。
    std::mutex m_drainMutex;
    std::condition_variable m_drainCondition;
    // 首次 Drain 写入后不改变：Job、执行、代理及监听收尾共用同一预算。
    std::optional<std::chrono::steady_clock::time_point> m_stopDeadline;
    DrainState m_drainState = DrainState::kIdle;
    // 本对象拥有线程，线程借用本对象及所有能力；Drain 超期后 App 仍须保留整代，直到成功收尾。
    std::thread m_drainThread;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_PLATFORM_GENERATION_H
