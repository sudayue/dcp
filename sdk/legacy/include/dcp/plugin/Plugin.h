#ifndef DCP_PLUGIN_PLUGIN_H
#define DCP_PLUGIN_PLUGIN_H

#include <chrono>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Types.h"

namespace dcp::plugin {
struct ExecutorSuccess
{
    using BufferOwner = std::unique_ptr<void, void (*)(void*) noexcept>;

    ExecutorSuccess() = default;
    explicit ExecutorSuccess(std::string bytes)
        : result(std::move(bytes))
    {
    }
    ExecutorSuccess(ExecutorSuccess&&) noexcept = default;
    ExecutorSuccess& operator=(ExecutorSuccess&& other) noexcept
    {
        if (this != &other) {
            // 短字符串移动赋值可能保留目标堆缓冲；替换时立即释放旧正文。
            std::string{}.swap(result);
            result = std::move(other.result);
            external = std::move(other.external);
        }
        return *this;
    }
    ExecutorSuccess(const ExecutorSuccess&) = delete;
    ExecutorSuccess& operator=(const ExecutorSuccess&) = delete;
    std::string_view Bytes() const noexcept { return external.owner ? external.bytes : std::string_view(result); }
    std::string result;

private:
    friend struct ExecutorBufferAccess;
    friend struct ExecutorOutcome;
    struct External
    {
        std::string_view bytes;
        BufferOwner owner{nullptr, nullptr};
    };
    External external;
};
struct ExecutorOutcome
{
    std::variant<ExecutorSuccess, execution_contract::ExecutionFailure> value;
    std::string message;

    static ExecutorOutcome Succeeded(std::string bytes, std::string message = {})
    {
        return {ExecutorSuccess{std::move(bytes)}, std::move(message)};
    }
    static ExecutorOutcome Failed(
        execution_contract::ExecutionCode code, std::string message, std::string diagnostics = {},
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    )
    {
        const auto fact = executionMayContinue ? execution_contract::ExecutionFact::kMayContinue
                                               : execution_contract::ExecutionFact::kUnspecified;
        return {
            execution_contract::ExecutionFailure::Create(code, fact, std::move(diagnostics), externalCode),
            std::move(message)
        };
    }
    static ExecutorOutcome Rejected(execution_contract::ExecutionCode code, std::string message)
    {
        return {
            execution_contract::ExecutionFailure::Create(code, execution_contract::ExecutionFact::kNotStarted),
            std::move(message)
        };
    }
    bool IsSucceeded() const noexcept { return std::holds_alternative<ExecutorSuccess>(value); }
    execution_contract::ExecutionCode Code() const noexcept
    {
        if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value)) {
            return failure->code;
        }
        return execution_contract::ExecutionCode::kSucceeded;
    }
    void ConfirmNotStarted()
    {
        auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        if (!failure) {
            throw std::invalid_argument("成功结果不能证明未启动");
        }
        failure->ConfirmNotStarted();
    }
    bool WasNotStarted() const noexcept
    {
        const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        return failure && failure->fact == execution_contract::ExecutionFact::kNotStarted;
    }
    bool ExecutionMayContinue() const noexcept
    {
        const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        return failure && failure->fact == execution_contract::ExecutionFact::kMayContinue;
    }
    std::string TakeResultData() &&
    {
        auto& success = std::get<ExecutorSuccess>(value);
        if (!success.external.owner) {
            return std::move(success.result);
        }
        return std::string(success.Bytes());
    }
};

/** @brief 初始化作者资源时借用的有效操作、字节上限和活动执行额度。 */
struct PluginExecutionConfig
{
    std::vector<EnabledOperation> operations;
    std::size_t maxActiveExecutions = 1;

    const EnabledOperation* FindOperation(std::string_view name) const noexcept
    {
        for (const auto& enabled : operations) {
            if (enabled.operation.name == name) {
                return &enabled;
            }
        }
        return nullptr;
    }
};

class PluginCaller;
struct PluginContextPorts;

/** @brief 有限进度快照；total=0 表示当前阶段总量未知。 */
struct WorkflowProgress
{
    std::string stage;
    std::size_t completed = 0;
    std::size_t total = 0;
};
/** @brief 仅借用当前执行会话；不得跨线程共享或越过 Execute 返回。
 * Call 等待期间让出 activity，普通结果（含子错误）恢复前重新获取。
 * 根停止/期限在受控等待边界终止当前执行；不得吞掉 Runtime 内部终止信号，或持锁调用 Call。
 */
class PluginExecutionContext final
{
public:
    /** @brief 构造无子调用端口的上下文，供算法适配单测使用；正式上下文由宿主提供。 */
    PluginExecutionContext() = default;
    PluginExecutionContext(const PluginExecutionContext&) = delete;
    PluginExecutionContext& operator=(const PluginExecutionContext&) = delete;
    PluginExecutionContext(PluginExecutionContext&&) = delete;
    PluginExecutionContext& operator=(PluginExecutionContext&&) = delete;

    std::string taskId;
    std::string rootTaskId;
    /// 本次调用的绝对期限，等待子调用期间继续计时。
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::size_t allowedThreads = 1;
    std::size_t maxResultSize = std::numeric_limits<std::size_t>::max();

    /** @brief 获取逻辑插件调用入口；调用方显式包含 Workflow.h。入口借用当前上下文。 */
    PluginCaller ForPlugin(std::string_view pluginId) const;
    const std::string& RootTaskId() const noexcept { return rootTaskId; }
    const std::string& TaskId() const noexcept { return taskId; }
    /** @brief 查询本次调用是否应停止，包括调用期限、当前算法看门狗、取消及宿主停止。 */
    bool StopRequested() const;
    /** @brief 接纳作者进度；无观察回调时仍检查值，非法值先于宿主停止检查抛出 invalid_argument。 */
    void ReportProgress(WorkflowProgress progress) const;

private:
    friend class PluginCaller;
    friend struct PluginContextPorts;
    explicit PluginExecutionContext(PluginContextPorts& ports);

    const PluginContextPorts* m_ports = nullptr;
};

/** @brief 作者执行栈拥有的原始输入；引用仅在 ReleaseInput 前有效，不允许异步借用。
 * ReleaseInput 在最后一次解析或外部 ABI 使用之后调用，同步释放正文和对应输入准入名额。
 */
class PluginExecutionRequest final
{
public:
    PluginExecutionRequest();
    PluginExecutionRequest(
        std::string id, std::string operationName, std::string input,
        PayloadEncoding selectedOutputEncoding = PayloadEncoding::kUnspecified
    );
    ~PluginExecutionRequest();
    PluginExecutionRequest(PluginExecutionRequest&&) noexcept;
    PluginExecutionRequest& operator=(PluginExecutionRequest&&) noexcept;
    PluginExecutionRequest(const PluginExecutionRequest&) = delete;
    PluginExecutionRequest& operator=(const PluginExecutionRequest&) = delete;
    const std::string& Input() const;
    void ReleaseInput() const noexcept;

    std::string requestId;
    std::string operation;
    /// 本次接纳前冻结的输出编码，业务必须生成此表示；不随操作默认值变化。
    PayloadEncoding selectedOutputEncoding = PayloadEncoding::kUnspecified;

private:
    friend class ExecutionRuntime;
    friend struct AbiInputAccess;
    // 先销毁正文，再归还运行时注入的输入信用；作者只控制 ReleaseInput。
    mutable std::shared_ptr<void> m_inputLifetime;
    mutable std::string m_input;
    mutable std::shared_ptr<void> m_nativeInput;
};

using ExecutionRequest = PluginExecutionRequest;
/** @brief 一代插件实体，集中拥有发布属性、业务实现及作者资源。
 * 派生类构造只建立安全属性；后台资源由 InitializeResources 创建，失败也须允许按期限排空。
 * 运行机制与本实体共享生命周期，业务返回、完成通知和资源排空分别确认。
 */
class Plugin
{
public:
    virtual ~Plugin() = default;
    /** @brief 执行已授权操作；上下文及请求只借用到返回，子调用等待由宿主管理。 */
    virtual ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) = 0;
    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;
    Plugin(Plugin&&) = delete;
    Plugin& operator=(Plugin&&) = delete;

    const PluginContract& Contract() const noexcept;
    const PluginPublishedLimits& PublishedLimits() const noexcept;
    std::string_view DisplayName() const noexcept;
    /** @brief 按冻结配置初始化本对象资源；失败填写 error，部分资源仍归本对象排空。 */
    virtual bool InitializeResources(const PluginExecutionConfig& configuration, std::string& error);
    /** @brief 在宿主首次停止期限内排空作者资源；false 保留整代，后续调用不延长期限。 */
    virtual bool DrainResourcesUntil(std::chrono::steady_clock::time_point deadline);

protected:
    Plugin(PluginContract contract, std::string displayName, PluginPublishedLimits limits);

private:
    const PluginContract m_contract;
    const std::string m_displayName;
    const PluginPublishedLimits m_limits;
};

enum class PluginLogLevel
{
    kInfo,
    kWarning,
    kError
};

/** @brief 查询宿主当前是否接纳此等级的消息。 */
bool IsPluginLogEnabled(PluginLogLevel level);

/** @brief 向宿主记录已格式化的消息，调用返回后不再借用正文。 */
void WritePluginLog(
    PluginLogLevel level, std::string_view message, std::source_location source = std::source_location::current()
);

/** @brief 仅在宿主接纳当前等级时同步构造日志消息。 */
template <typename TMessage>
void LogPlugin(PluginLogLevel level, TMessage message, std::source_location source = std::source_location::current())
{
    if (IsPluginLogEnabled(level)) {
        WritePluginLog(level, message(), source);
    }
}
}  // namespace dcp::plugin

#endif  // DCP_PLUGIN_PLUGIN_H
