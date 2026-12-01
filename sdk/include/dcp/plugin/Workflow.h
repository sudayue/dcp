#ifndef DCP_PLUGIN_WORKFLOW_H
#define DCP_PLUGIN_WORKFLOW_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Types.h"

namespace dcp::execution_contract {
/** @brief 成功执行的实际实现和进程实例回执。 */
struct ExecutionReceipt
{
    PluginRelease target;
    std::string operation;
    std::string pluginInstanceId;
    friend bool operator==(const ExecutionReceipt&, const ExecutionReceipt&) noexcept = default;
};
/** @brief 校验实际发布、操作及进程回执，不构造载荷或管理运行生命周期。 */
std::optional<std::string> ValidateExecutionReceipt(const ExecutionReceipt& receipt);

/** @brief 正式成功结果拥有完整业务载荷及必需的实际回执。 */
struct ExecutionSuccess
{
    PayloadEncoding resultEncoding;
    std::string resultData;
    ExecutionReceipt receipt;
    ExecutionSuccess(ExecutionSuccess&&) noexcept = default;
    ExecutionSuccess& operator=(ExecutionSuccess&&) noexcept = default;
    ExecutionSuccess(const ExecutionSuccess&) = delete;
    ExecutionSuccess& operator=(const ExecutionSuccess&) = delete;
    /** @brief 接管成功字节和实际回执；由成功构造入口建立完整合同。 */
    ExecutionSuccess(PayloadEncoding resultEncoding, std::string resultData, ExecutionReceipt receipt)
        : resultEncoding(resultEncoding)
        , resultData(std::move(resultData))
        , receipt(std::move(receipt))
    {
    }
};
/** @brief 成功/失败由互斥值分支表达；共同说明及对应分支字段直接读取。 */
struct ExecutionOutcome
{
    std::variant<ExecutionSuccess, ExecutionFailure> value = ExecutionFailure{};
    std::string message;

    /** @brief 建立完整成功结果；编码或实际回执非法时抛出 std::invalid_argument。 */
    static ExecutionOutcome Succeeded(
        PayloadEncoding resultEncoding, std::string resultData, std::string message, ExecutionReceipt receipt
    );
    /** @brief 建立带诊断与外部码的失败值；可能继续只报告事实，不证明真实退出。 */
    static ExecutionOutcome Failed(
        ExecutionCode code, std::string message, std::string diagnostics = {},
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    );
    /** @brief 可信适配层尚未发送执行时拒绝；保留失败码及未启动证明。 */
    static ExecutionOutcome Rejected(ExecutionCode code, std::string message);
    /** @brief 确认尚未启动；成功或可能继续的结果抛出 std::invalid_argument。 */
    void ConfirmNotStarted();
    bool WasNotStarted() const noexcept;
    bool ExecutionMayContinue() const noexcept;
    /** @brief 从结果分支推导状态码，不另存可分离的成功标志。 */
    ExecutionCode Code() const noexcept;
    bool IsSucceeded() const noexcept;
    /** @brief 移出并清空成功字节，保留编码和回执；失败返回空字节，不重编码或复制。 */
    std::string TakeResultData() &&;
};

}  // namespace dcp::execution_contract

namespace dcp::plugin {
enum class CallFailurePolicy
{
    kCollectAll,
    kStopPending,
};
struct CallOptions
{
    std::size_t maxInFlight = 4;
    CallFailurePolicy failurePolicy = CallFailurePolicy::kCollectAll;
};
struct CallFailure
{
    execution_contract::ExecutionCode code;
    std::string message;
    std::string diagnostics;
    std::optional<int> externalCode = std::nullopt;
    bool executionMayContinue = false;
};
template <typename TValue>
using CallResult = std::variant<TValue, CallFailure>;
struct CallNotDispatched
{
};
using CallItemSummary = std::variant<execution_contract::ExecutionReceipt, CallFailure, CallNotDispatched>;
using CallSummary = std::vector<CallItemSummary>;

class PluginExecutionContext;
/** @brief 固定逻辑插件的调用入口；仅借用父上下文，不得越过 Execute 返回。
 * 参数为业务自行编码的原始正文；平台从根接纳时冻结的发布选择操作和编码。
 */
class PluginCaller final
{
public:
    using InputPreparer = std::function<CallResult<std::string>(std::size_t)>;
    using ResultConsumer =
        std::function<std::optional<CallFailure>(std::size_t, execution_contract::ExecutionOutcome&&)>;

    /** @brief 发起一次原始字节调用，继承父期限，结果受目标操作固定上限约束。 */
    execution_contract::ExecutionOutcome Call(std::string_view operation, std::string parameters) const;
    /** @brief 有界小集合，结果保持输入顺序；所有参数所有权转移给运行时。 */
    std::vector<execution_contract::ExecutionOutcome> Call(
        std::string_view operation, std::vector<std::string> parameters, CallOptions options = {}
    ) const;
    /** @brief 惰性窗口；准备和消费串行运行于父 activity，通信回调不保存业务闭包。
     * consume 返回失败或抛异常时记录该项；StopPending 阻止随后派发。
     * 消费者可以只读或移动结果；返回后运行时销毁剩余正文，再归还窗口结果额度。
     * 摘要只保留失败、真实回执或未派发状态；消费者自行移走的正文由消费者管理。
     */
    CallSummary Call(
        std::string_view operation, std::size_t count, InputPreparer prepare, ResultConsumer consume,
        CallOptions options = {4, CallFailurePolicy::kStopPending}
    ) const;

private:
    friend class PluginExecutionContext;
    PluginCaller(const PluginExecutionContext& context, std::string pluginId);
    const PluginExecutionContext& m_context;
    std::string m_pluginId;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGIN_WORKFLOW_H
