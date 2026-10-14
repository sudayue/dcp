#include "PlatformGeneration.h"

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <brpc/server.h>

#include "ControlRuntime.h"
#include "ExecutionRuntime.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "infra/storage/FileStore.h"

namespace dcp {
namespace {
/** @brief 为控制端 HTTP 提供本代载荷统计；按值捕获存储所有权，避免回调借用整代对象。 */
HttpGatewayQueries MakePayloadQueries(const std::shared_ptr<storage::FileStore>& files)
{
    HttpGatewayQueries queries;
    queries.payload = [files] {
        const auto stored = files->Snapshot();
        return PlatformPayloadStatistics{stored.usedSize, stored.reservedSize, stored.entries, stored.activeReaders};
    };
    return queries;
}

/** @brief combined 共享的 Workflow 协议入口，只按本跳来源选择正式角色适配器。
 * 控制和执行能力都实现同一 WorkflowService，不能在同一个 Server 重复注册这个服务描述符。
 * requester_instance_id 是本跳直接发起者，caller_* 保留执行父任务的节点/插件身份。
 * 本类不认证请求或建立任务绑定；身份、权限、输入及完成权仍由选中的适配器处理。
 * 单继承仅实现 protobuf 要求的协议接口；两个共享服务的所有权由 SharedTaskServices 组合。
 */
class SharedWorkflowRpc final : public workflow::v10::WorkflowService
{
public:
    SharedWorkflowRpc(ControlRuntime& control, ExecutionRuntime& execution)
        : m_controlWorkflow(control.TaskTransport())
        , m_pluginWorkflow(execution.TaskTransport())
    {
    }

    void InvokeChildStream(
        google::protobuf::RpcController* controller, const workflow::v10::ChildTaskHeader* request,
        workflow::v10::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        // 节点验证插件父任务后转发到控制端，本跳 requester 已换成父节点 UUID，应进入控制任务树。
        // 插件直接调用本机节点时 requester 是插件 UUID，应先进入执行端验证；空请求也交由其边界处理。
        if (request && request->requester_instance_id() == request->caller_node_instance_id()) {
            m_controlWorkflow.InvokeChildStream(controller, request, response, done);
            return;
        }
        m_pluginWorkflow.InvokeChildStream(controller, request, response, done);
    }

    void CancelChild(
        google::protobuf::RpcController* controller, const workflow::v10::CancelChildRequest* request,
        execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        // CancelChild 没有 caller_node 字段，以 requester 是否为父插件区分本机插件入口和控制入口。
        // 不匹配只决定交给控制适配器，并不说明来源合法；它仍须核对准确的父节点/父插件绑定。
        if (request && request->requester_instance_id() == request->caller_plugin_instance_id()) {
            m_pluginWorkflow.CancelChild(controller, request, response, done);
            return;
        }
        m_controlWorkflow.CancelChild(controller, request, response, done);
    }

private:
    workflow::v10::WorkflowService& m_controlWorkflow;
    workflow::v10::WorkflowService& m_pluginWorkflow;
};

/** @brief combined 共享的退出报告入口，根据本机拥有的准确任务来源选择适配器。
 * 本机插件报告与其他执行节点提交的报告共用线上服务描述符。
 * combined 的本机执行向控制任务树报告时使用已绑定的本地端口，不绕回共享 RPC。
 * 两端的报告校验与状态迁移不同，本类只路由，不合并其业务状态或完成权。
 */
class SharedExecutionReportRpc final : public execution::v10::ExecutionReportService
{
public:
    SharedExecutionReportRpc(ControlRuntime& control, ExecutionRuntime& execution)
        : m_controlReports(control.TaskTransport())
        , m_pluginReports(execution.TaskTransport())
        , m_tasks(execution.Tasks())
    {
    }

    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v10::ExecutionStateReport* request,
        execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        // taskId 与 reporter 插件 UUID 必须同时匹配本机活动任务或已回收报告的幂等记录。
        // 不能只根据接收端 endpoint 或任务编号判断，还须匹配报告插件实例，隔离同端点的实例替换。
        if (request && m_tasks.OwnsExecutionReport(request->state().task_id(), request->reporter_instance_id())) {
            m_pluginReports.ReportExecutionState(controller, request, response, done);
            return;
        }
        // 其余交给控制端核对绑定：通常是节点报告，也可能是本机幂等记录回收后的插件迟到退出报告。
        m_controlReports.ReportExecutionState(controller, request, response, done);
    }

private:
    execution::v10::ExecutionReportService& m_controlReports;
    execution::v10::ExecutionReportService& m_pluginReports;
    NodeExecutionService& m_tasks;
};

/** @brief 拥有两个独立共享协议适配器，使 Workflow 与退出报告各自注册一次。
 * 适配器借用角色能力，Server 又借用适配器；成功排空后必须依次销毁 Server、适配器和角色能力。
 */
class SharedTaskServices final
{
public:
    SharedTaskServices(ControlRuntime& control, ExecutionRuntime& execution)
        : m_workflow(control, execution)
        , m_reports(control, execution)
    {
    }

    /** @brief 注册共享服务但不交出所有权；失败抛异常，由整代保留已登记服务并统一回滚。 */
    void RegisterServices(brpc::Server& server)
    {
        // 第二项注册失败时第一项可能已被 Server 借用，不能在这里销毁或替换任何适配器。
        auto result = server.AddService(&m_workflow, brpc::SERVER_DOESNT_OWN_SERVICE);
        if (result != 0) {
            ERRLOG("WorkflowService 服务注册失败, result: {}", result);
            throw std::runtime_error("Platform combined 共享任务服务注册失败");
        }
        result = server.AddService(&m_reports, brpc::SERVER_DOESNT_OWN_SERVICE);
        if (result != 0) {
            ERRLOG("ExecutionReportService 服务注册失败, result: {}", result);
            throw std::runtime_error("Platform combined 共享任务服务注册失败");
        }
    }

private:
    SharedWorkflowRpc m_workflow;
    SharedExecutionReportRpc m_reports;
};
}  // namespace

/** @brief 完整的 combined 角色；先建立执行与控制能力，再绑定端口和共享 RPC。
 * 控制能力借用本机执行入口，执行能力借用控制登记/任务端口，共享 RPC 借用两者。
 * 构造不开放监听或启动线程；成功排空后，成员逆序释放共享 RPC、控制能力和执行能力。
 */
struct PlatformGeneration::CombinedRuntime
{
    CombinedRuntime(
        const PlatformOptions& options, const std::string& instanceId, const std::shared_ptr<storage::FileStore>& files
    )
        : execution(options, instanceId)
        , control(
              options, instanceId, files, MakePayloadQueries(files), &execution.Tasks(),
              &execution.PublicationTransport()
          )
    {
        // 控制能力已完整构造，才能把登记、授权、报告和子调用端口绑定到执行能力。
        execution.BindControl(control.ExecutionPorts());
        // BindControl 会建立执行侧的 TaskTransport；共享适配器借用它，因此延迟到这里才构造。
        sharedTasks = std::make_unique<SharedTaskServices>(control, execution);
    }

    void RegisterServices(brpc::Server& server)
    {
        // 两个能力仍注册各自专属 RPC；同名 Workflow/报告服务改由 sharedTasks 统一登记。
        constexpr bool kRegisterSharedTaskServices = false;
        control.RegisterServices(server, kRegisterSharedTaskServices);
        execution.RegisterServices(server, kRegisterSharedTaskServices);
        sharedTasks->RegisterServices(server);
    }

    void CloseAdmissions()
    {
        // 控制端先拒绝新 Job，再关闭本机执行入口；既有任务仍可查询、取消并报告真实退出。
        control.CloseAdmissions();
        execution.CloseAdmissions();
    }

    // 声明顺序也是所有权合同：构造执行 → 控制 → 共享 RPC，析构反向，不能按名字重排。
    ExecutionRuntime execution;
    ControlRuntime control;
    std::unique_ptr<SharedTaskServices> sharedTasks;
};

PlatformGeneration::PlatformGeneration(const PlatformOptions& options)
    : m_options(options)
    , m_instanceId(GenerateUuidV4())
    , m_rpc(std::make_unique<brpc::Server>())
{
}

PlatformGeneration::~PlatformGeneration()
{
    if (m_drainThread.joinable()) {
        // 超期的 Drain 可能仍有线程使用角色、Server 和本对象；成员析构会使这些借用悬空。
        // App 必须保留未排空整代；违反此合同只能失败退出，不能继续释放资源。
        if (m_drainState != DrainState::kComplete) {
            ERRLOG("Platform 整代析构前收尾未完成，阻止销毁仍被借用的组件");
            std::_Exit(2);
        }
        // kComplete 是业务收尾结果，join 另外保证发布结果的线程本身也已返回。
        m_drainThread.join();
    }
}

void PlatformGeneration::Prepare()
{
    // 每代使用独立载荷目录，避免重启后把旧实例数据当成本代载荷；存储寿命覆盖角色及其统计回调。
    storage::FileStoreOptions fileOptions;
    fileOptions.directory = m_options.payloadDirectory / m_instanceId;
    fileOptions.cleanupInactiveGenerations = true;
    fileOptions.maxTotalSize = m_options.maxPayloadCacheSize;
    fileOptions.maxFileSize = m_options.maxInputSize;
    fileOptions.minFreeSize = m_options.results.minFreeSize;
    m_files = std::make_shared<storage::FileStore>(std::move(fileOptions));

    // 完整角色构造失败时没有后台任务或 Server 借用；成功后整代持有它，再登记 RPC。
    switch (m_options.role) {
        case PlatformRole::kControl:
            // 两个空端口分别表示没有本机任务服务和发布适配器，控制端通过正式 RPC 派发到执行节点。
            m_role = std::make_unique<ControlRuntime>(
                m_options, m_instanceId, m_files, MakePayloadQueries(m_files), nullptr, nullptr
            );
            break;
        case PlatformRole::kExecution: {
            // 远端登记客户端、任务代理和控制端口先全部建立；绑定异常时局部对象可直接安全销毁。
            auto execution = std::make_unique<ExecutionRuntime>(m_options, m_instanceId);
            execution->BindRemoteControl(m_options);
            m_role = std::move(execution);
            break;
        }
        case PlatformRole::kCombined:
            // combined 的本地端口绑定在组合对象构造内完成，不经过本机控制 RPC。
            m_role = std::make_unique<CombinedRuntime>(m_options, m_instanceId, m_files);
            break;
        default:
            throw std::logic_error("Platform 角色无效");
    }
    // std::visit 会为 variant 的每种类型编译这段代码；monostate 没有服务，须用 if constexpr 排除。
    // 其余分支都已经进入 m_role，AddService 即使部分成功，借用对象也持续保活至 Server 析构。
    std::visit(
        [this](auto& role) {
            using Role = std::decay_t<decltype(role)>;
            if constexpr (!std::is_same_v<Role, std::monostate>) {
                role->RegisterServices(*m_rpc);
            }
        },
        m_role
    );
}

void PlatformGeneration::Start()
{
    Prepare();
    CheckStartStage(PlatformStartStage::kBindings);
    // role 的具体类型选择对应的 StartRole 重载，每种角色的完整启动次序在一个函数内可见。
    std::visit(
        [this](auto& role) {
            using Role = std::decay_t<decltype(role)>;
            if constexpr (!std::is_same_v<Role, std::monostate>) {
                StartRole(*role);
            }
        },
        m_role
    );
}

void PlatformGeneration::StartRole(ControlRuntime& control)
{
    // 控制后台服务先可用，再开放内部 RPC，最后开放北向 HTTP 并发布 ready。
    CheckStartStage(PlatformStartStage::kControl);
    control.Start();
    StartRpc();
    // control 没有本机登记操作；仍保留统一的故障观察点，验证此处失败时的正式回滚。
    CheckStartStage(PlatformStartStage::kRegistration);
    CheckStartStage(PlatformStartStage::kHttp);
    control.StartHttp(m_options.httpPort);
    CheckStartStage(PlatformStartStage::kReady);
    control.SetReady();
}

void PlatformGeneration::StartRole(ExecutionRuntime& execution)
{
    // 插件目录和任务服务先建立运行能力；RPC 监听成功后才允许执行入口 ready 和节点登记。
    CheckStartStage(PlatformStartStage::kPluginDirectory);
    execution.StartPlugins();
    CheckStartStage(PlatformStartStage::kTaskService);
    execution.StartTasks();
    // execution 不启动控制服务或 HTTP，但仍经过 kControl/kHttp/kReady 的既有故障边界。
    CheckStartStage(PlatformStartStage::kControl);
    StartRpc();
    execution.SetReady();
    CheckStartStage(PlatformStartStage::kRegistration);
    execution.StartSession();
    CheckStartStage(PlatformStartStage::kHttp);
    CheckStartStage(PlatformStartStage::kReady);
}

void PlatformGeneration::StartRole(CombinedRuntime& combined)
{
    // 两项能力的端口已绑定；先启动双方后台服务，使后续本地登记能访问完整的控制目录。
    CheckStartStage(PlatformStartStage::kPluginDirectory);
    combined.execution.StartPlugins();
    CheckStartStage(PlatformStartStage::kTaskService);
    combined.execution.StartTasks();
    CheckStartStage(PlatformStartStage::kControl);
    combined.control.Start();
    StartRpc();
    combined.execution.SetReady();
    CheckStartStage(PlatformStartStage::kRegistration);
    combined.execution.StartSession();
    // 本机执行节点登记成功后才开放 HTTP，避免北向接纳时本地执行目标尚不可见。
    CheckStartStage(PlatformStartStage::kHttp);
    combined.control.StartHttp(m_options.httpPort);
    CheckStartStage(PlatformStartStage::kReady);
    combined.control.SetReady();
}

void PlatformGeneration::StartRpc()
{
    CheckStartStage(PlatformStartStage::kRpc);
    brpc::ServerOptions rpcOptions;
    rpcOptions.num_threads = static_cast<int>(m_options.rpcThreads);
    if (m_rpc->Start(m_options.rpcEndpoint.c_str(), &rpcOptions) != 0) {
        throw std::runtime_error("Platform RPC endpoint 监听失败");
    }
    // 这只记录 Server 启动事实；后续登记/HTTP 阶段失败时，回滚仍必须 Stop/Join。
    m_rpcStarted = true;
}

void PlatformGeneration::StopRpc()
{
    if (m_rpcStarted) {
        // 角色先确认报告和任务借用排空，才会来到这里；Join 不能替代随后独立的代理/HTTP 尾部等待。
        m_rpc->Stop(0);
        m_rpc->Join();
        m_rpcStarted = false;
    }
}

void PlatformGeneration::CheckStartStage(PlatformStartStage stage) const
{
    if (m_options.failStartStage && m_options.failStartStage(stage)) {
        throw std::runtime_error("Platform 启动阶段故障注入");
    }
}

void PlatformGeneration::CloseAdmissions()
{
    // Close 只撤销新的业务准入，不启动收尾线程；构造角色之前调用则没有需要关闭的入口。
    std::visit(
        [](auto& role) {
            using Role = std::decay_t<decltype(role)>;
            if constexpr (!std::is_same_v<Role, std::monostate>) {
                role->CloseAdmissions();
            }
        },
        m_role
    );
}

bool PlatformGeneration::Drain()
{
    std::unique_lock<std::mutex> lock(m_drainMutex);
    if (!m_stopDeadline) {
        // 首次停止固定整代预算；失败后的复核不能用新期限掩盖原来的超期。
        m_stopDeadline = std::chrono::steady_clock::now() + m_options.shutdownTimeout;
    }
    if (m_drainState == DrainState::kComplete) {
        return true;
    }
    if (m_drainState == DrainState::kIncomplete) {
        // 上次尝试已发布失败结果，但线程可能仍在返回；先在锁外 join，再允许替换线程对象。
        lock.unlock();
        m_drainThread.join();
        lock.lock();
        m_drainState = DrainState::kIdle;
    }
    if (m_drainState == DrainState::kIdle) {
        m_drainState = DrainState::kPending;
        try {
            // Join/停止组件可能阻塞超过期限。让本对象拥有工作线程，调用者只等到首次截止时间。
            // 线程借用 this，超期返回并不取消工作，也不允许 App 销毁本代。
            m_drainThread = std::thread([this, deadline = *m_stopDeadline] {
                bool clean = false;
                try {
                    clean = DrainUntil(deadline);
                } catch (...) {
                    // 异常不能证明借用已结束，按失败保留资源；此处不把异常传播出线程入口。
                    ERRLOG("Platform 整代收尾异常，保留资源供重试");
                }
                // 不在收尾锁内操作业务或执行回调；这里只提交本轮结果并唤醒等待者。
                std::lock_guard<std::mutex> completedLock(m_drainMutex);
                m_drainState = clean ? DrainState::kComplete : DrainState::kIncomplete;
                m_drainCondition.notify_all();
            });
        } catch (...) {
            // 线程尚未创建成功，允许下次再尝试，但仍保留首次停止期限。
            m_drainState = DrainState::kIdle;
            return false;
        }
    }
    // 超期且仍为 kPending 时返回 false，原线程继续；失败也可能来自代理尾部，而非算法仍在运行。
    // 已关闭的 RPC 不会重开，下一次 Drain 只能观察当前收尾或沿原期限复核。
    m_drainCondition.wait_until(lock, *m_stopDeadline, [this] { return m_drainState != DrainState::kPending; });
    return m_drainState == DrainState::kComplete;
}

bool PlatformGeneration::DrainUntil(std::chrono::steady_clock::time_point deadline)
{
    return std::visit(
        [this, deadline](auto& role) {
            using Role = std::decay_t<decltype(role)>;
            if constexpr (std::is_same_v<Role, std::monostate>) {
                // 构造失败时尚未登记服务、开放监听或启动后台任务。
                return true;
            } else {
                return DrainRole(*role, deadline);
            }
        },
        m_role
    );
}

bool PlatformGeneration::DrainRole(ControlRuntime& control, std::chrono::steady_clock::time_point deadline)
{
    // 先关闭任务树和输入流，再撤销 Job/HTTP 准入；排空 Job 后仍保留任务状态 RPC。
    control.CloseTasks();
    control.CloseAdmissions();
    control.DrainJobs();
    // 业务完成通知不等于真实执行退出；控制侧未知执行和传输借用均收敛后才能停止 RPC。
    if (!control.WaitTasksDrained(deadline)) {
        ERRLOG("Platform控制端仍有未知执行或传输借用，保留状态监听和真实信用");
        return false;
    }
    StopRpc();
    // HTTP 由独立 Server 提供，下载租约和发送尾部不能靠内部 RPC 的 Join 证明已释放。
    control.JoinHttp();
    control.StopServices();
    return true;
}

bool PlatformGeneration::DrainRole(ExecutionRuntime& execution, std::chrono::steady_clock::time_point deadline)
{
    // 先拒绝新的代理调用和本机执行，仍允许既有任务取消、查询以及向控制端确认最终退出报告。
    execution.CloseInvocations();
    execution.CloseAdmissions();
    if (!execution.DrainTasks(deadline)) {
        ERRLOG("Platform实际执行未排空，保留状态监听与组件并拒绝重启");
        return false;
    }
    // 最终报告确认前保留 RPC；Join 后仍须独立等待客户端及其捕获尾部。
    StopRpc();
    // 入站 Server 已 Join，但出站子调用的 Controller、回调及捕获仍可能存活，须单独排空。
    if (!execution.DrainControlProxy(deadline)) {
        ERRLOG("Platform 子调用代理尾部未在停止期限内排空，保留组件并拒绝重启");
        return false;
    }
    // 最后才停止报告会话和插件目录，避免执行排空过程中失去报告来源或状态查询能力。
    execution.StopServices();
    return true;
}

bool PlatformGeneration::DrainRole(CombinedRuntime& combined, std::chrono::steady_clock::time_point deadline)
{
    // Job 仍可能借用本机执行，执行退出报告又借用控制任务树；两端都排空前不能销毁任何一方。
    combined.control.CloseTasks();
    combined.execution.CloseInvocations();
    combined.CloseAdmissions();
    combined.control.DrainJobs();
    // 顺序不可互换：本机执行及其最终报告先结束，控制任务树再确认没有未知执行或传输借用。
    if (!combined.execution.DrainTasks(deadline)) {
        ERRLOG("Platform实际执行未排空，保留状态监听与组件并拒绝重启");
        return false;
    }
    if (!combined.control.WaitTasksDrained(deadline)) {
        ERRLOG("Platform控制端仍有未知执行或传输借用，保留状态监听和真实信用");
        return false;
    }
    // 在最终执行报告确认前保留 RPC；监听 Join 后仍须独立等待客户端及 HTTP 尾部。
    StopRpc();
    // combined 使用本地控制端口，没有远端子调用代理；HTTP 尾部仍需独立等待。
    combined.control.JoinHttp();
    // 执行会话可能通知控制目录，先停止通知来源，再停止节点目录及投影。
    combined.execution.StopServices();
    combined.control.StopServices();
    return true;
}

ControlRuntime* PlatformGeneration::FindControl() const
{
    // decay_t 去除 visit 参数的 const/引用，按 variant 的存储类型判断能力，不额外维护能力标志。
    // 返回裸指针只表示借用，所有权仍在 m_role；缺失能力的查询默认值由调用入口明确决定。
    return std::visit(
        [](const auto& role) -> ControlRuntime* {
            using Role = std::decay_t<decltype(role)>;
            if constexpr (std::is_same_v<Role, std::unique_ptr<ControlRuntime>>) {
                return role.get();
            } else if constexpr (std::is_same_v<Role, std::unique_ptr<CombinedRuntime>>) {
                return &role->control;
            } else {
                return nullptr;
            }
        },
        m_role
    );
}

ExecutionRuntime* PlatformGeneration::FindExecution() const
{
    // 单 execution 和 combined 都拥有执行能力；control 与未构造状态均返回正常缺失。
    return std::visit(
        [](const auto& role) -> ExecutionRuntime* {
            using Role = std::decay_t<decltype(role)>;
            if constexpr (std::is_same_v<Role, std::unique_ptr<ExecutionRuntime>>) {
                return role.get();
            } else if constexpr (std::is_same_v<Role, std::unique_ptr<CombinedRuntime>>) {
                return &role->execution;
            } else {
                return nullptr;
            }
        },
        m_role
    );
}

const std::string& PlatformGeneration::InstanceId() const noexcept
{
    return m_instanceId;
}

std::uint64_t PlatformGeneration::LocalDispatchCount() const
{
    if (const auto* control = FindControl()) {
        return control->LocalDispatchCount();
    }
    return 0;
}

bool PlatformGeneration::IsNodeRegistered(const std::string& endpoint) const
{
    const auto* control = FindControl();
    return control && control->IsNodeRegistered(endpoint);
}

std::size_t PlatformGeneration::PluginChannelCount() const
{
    if (const auto* execution = FindExecution()) {
        return execution->PluginChannelCount();
    }
    return 0;
}

std::vector<execution_contract::ExecutionState> PlatformGeneration::ExecutionStates() const
{
    if (const auto* execution = FindExecution()) {
        return execution->ExecutionStates();
    }
    return {};
}

TaskInvocationClient& PlatformGeneration::ChildProxy()
{
    auto* execution = FindExecution();
    if (!execution) {
        throw std::logic_error("当前节点没有子调用代理");
    }
    return execution->ChildProxy();
}
}  // namespace dcp
