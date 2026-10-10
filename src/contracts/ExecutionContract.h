/**
 * @file ExecutionContract.h
 * @brief Platform 与 Plugin 的共同执行值合同
 */

#ifndef DCP_CONTRACTS_EXECUTION_CONTRACT_H
#define DCP_CONTRACTS_EXECUTION_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "ExecutionPayload.h"
#include "PluginDescriptor.h"

namespace dcp::execution_contract {

/** @brief 已由平台适配层校验的单次业务执行输入。 */
struct ExecutionRequest
{
    std::string requestId;
    std::string operation;
    ExecutionPayload input;
    /// 尚未派发或独立计算消费者正常缺失；正式任务由 Platform 绑定一次后填写。
    std::optional<std::string> taskId = std::nullopt;
    /// 根归属用于业务溯源与数据撤销，不授予调用权限。
    std::string rootTaskId{};
};

/** @brief 精确的实现身份；操作与输入合同由 request 表达。 */
struct ExecutionTarget
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};

/** @brief 比较精确发布身份，三个字段均参与；不支持空版本或摘要的通配。 */
bool operator==(const ExecutionTarget& left, const ExecutionTarget& right) noexcept;
bool operator!=(const ExecutionTarget& left, const ExecutionTarget& right) noexcept;

/** @brief RPC 适配层建立的拥有输入的执行封装；期限表示本跳剩余毫秒。 */
struct ExecutionInvocation
{
    ExecutionTarget target;
    ExecutionRequest request;
    std::uint64_t remainingTimeoutMs = 120000;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    /// InvokeChild 使用；接收方必须验证当前绑定，不能只相信这些文本标识。
    std::optional<std::string> callerTaskId = std::nullopt;
    /// 控制选择的准确插件实例；执行节点只能预留该实例，不得过时后换实例重派。
    std::string expectedPluginInstanceId{};
    std::string expectedNodeInstanceId{};
    std::string expectedControlInstanceId{};
    /// RPC 适配层填写本跳请求方；业务调用者不能自行建立实例绑定。
    std::string requesterInstanceId{};
    std::string callerPluginInstanceId{};
};

/** @brief 成功执行的实际实现和进程实例回执。 */
struct ExecutionReceipt
{
    ExecutionTarget target;
    std::string operation;
    std::string pluginInstanceId;
};

/** @brief 从已校验执行封装生成精确路由条件，值拥有全部文本。 */
PluginSelection MakePluginSelection(const ExecutionInvocation& invocation);

/** @brief 跨内部层级共享的执行结果码 */
enum class ExecutionCode
{
    kSucceeded,
    kInvalidArgument,
    kNotFound,
    kUnavailable,
    kExecutionFailed,
    kTimeout,
    kTransportFailure,
    kInstanceMismatch,
    kInternal,
    kCancelled,
    kStopping,
    kNotDispatched,
};

/** @brief 保证成功载荷与失败状态互斥的执行结果 */
class ExecutionOutcome final
{
public:
    /** @brief 构造成功结果 */
    static ExecutionOutcome Succeeded(std::string resultData, std::string message = {});

    /** @brief 构造带业务 schema 的成功结果，跨 RPC 时同时保留实际实例回执。 */
    static ExecutionOutcome Succeeded(
        ExecutionPayload result, std::string message = {}, std::optional<ExecutionReceipt> receipt = std::nullopt
    );

    /**
     * @brief 构造失败结果
     * @throws std::invalid_argument 当 code 为 kSucceeded 时
     */
    static ExecutionOutcome Failed(ExecutionCode code, std::string message);
    /** @brief 可信适配层尚未发送执行时拒绝；保留失败码并附带未启动证明。 */
    static ExecutionOutcome Rejected(ExecutionCode code, std::string message);
    /** @brief 可信适配层在尚未发送执行时确认；与逻辑失败码独立，不证明任何已发送执行退出。 */
    void ConfirmNotStarted();
    bool WasNotStarted() const noexcept;

    /**
     * @brief 构造失败结果并携带有限诊断；诊断与成功结果使用独立字段
     * @throws std::invalid_argument 当 code 为 kSucceeded 时
     */
    static ExecutionOutcome Failed(
        ExecutionCode code, std::string message, std::string diagnostics,
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    );

    /** @brief 返回执行结果码 */
    ExecutionCode Code() const noexcept;

    /** @brief 判断执行是否成功 */
    bool IsSucceeded() const noexcept;

    /** @brief 返回成功结果的业务字节；失败时恒为空。 */
    const std::string& ResultData() const;
    /** @brief 返回拥有的成功载荷及 schema；失败时载荷为空。 */
    const ExecutionPayload& Result() const noexcept;
    /** @brief 取走成功载荷，不进行字节重编码。 */
    ExecutionPayload TakeResult() && noexcept;
    /** @brief 返回实际实现回执；执行器内部尚未进入 RPC 边界时允许正常缺失。 */
    const std::optional<ExecutionReceipt>& Receipt() const noexcept;

    /** @brief 取走成功业务字节的所有权，移动后本对象结果字节为空。 */
    std::string TakeResultData() &&;

    /** @brief 返回有限大小的错误诊断；成功时恒为空，不作为成功结果解释。 */
    const std::string& Diagnostics() const noexcept;

    /** @brief 返回错误响应之后算法仍可能运行的事实。 */
    bool ExecutionMayContinue() const noexcept;

    /** @brief 返回外部算法原始错误码；平台自身错误没有此值。 */
    std::optional<int> ExternalCode() const noexcept;

    /** @brief 返回执行结果说明 */
    const std::string& Message() const noexcept;

private:
    ExecutionOutcome(
        ExecutionCode code, ExecutionPayload result, std::string message,
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    );

    ExecutionCode m_code;
    ExecutionPayload m_result;
    std::optional<ExecutionReceipt> m_receipt;
    std::string m_message;
    std::optional<int> m_externalCode;
    std::string m_diagnostics;
    bool m_executionMayContinue = false;
    bool m_notStarted = false;
};

/** @brief 校验成功结果与冻结的输出合同及实现回执；失败结果原样有效。
 * 缺失 schema 或回执允许作为执行器候选结果，通信适配层须另外要求字段完整。
 * expectedInstanceId 非空时复核实际实例；实例失配保留执行可能继续的事实。
 */
std::optional<ExecutionOutcome> ValidateExecutionResult(
    const ExecutionOutcome& outcome, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view expectedInstanceId = {}
);

/** @brief 在业务提交前校验候选结果并补齐冻结 schema 与本次实际实例回执。
 * 本函数只转换拥有的值，不发布数据、不记录终态、不证明执行退出。
 */
ExecutionOutcome PrepareExecutionResult(
    ExecutionOutcome outcome, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view instanceId
);

/**
 * @brief 单次计算的完成通知；允许在发起函数返回前执行
 * @note 必须非空且只交付一次；正常失败通过结果交付，接纳后不得再向调用者抛异常。
 *       完成函数不得抛异常，也不得同步等待自身所在服务停止。
 */
using ExecutionDone = std::function<void(ExecutionOutcome)>;

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_EXECUTION_CONTRACT_H
