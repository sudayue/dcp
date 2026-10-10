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
#include <variant>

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

/** @brief 失败响应携带的执行事实；不代表执行排空状态。 */
enum class ExecutionFact
{
    kUnspecified,
    kNotStarted,
    kMayContinue,
};
/** @brief 成功结果只拥有业务载荷及可正常缺失的实际回执。 */
struct ExecutionSuccess
{
    ExecutionPayload result;
    std::optional<ExecutionReceipt> receipt = std::nullopt;
};
/** @brief 失败结果不拥有成功载荷；code 必须为失败码，输入由构造入口或信任边界校验。 */
struct ExecutionFailure
{
    ExecutionCode code = ExecutionCode::kInternal;
    std::string diagnostics;
    std::optional<int> externalCode = std::nullopt;
    ExecutionFact fact = ExecutionFact::kUnspecified;
};
/** @brief 成功/失败由互斥值分支表达；共同说明及对应分支字段直接读取。 */
struct ExecutionOutcome
{
    std::variant<ExecutionSuccess, ExecutionFailure> value;
    std::string message;

    /** @brief 建立拥有 inline 字节的候选成功值，schema 和回执由提交边界补齐。 */
    static ExecutionOutcome Succeeded(std::string resultData, std::string message = {});
    /** @brief 建立带载荷的成功分支；回执在执行器候选阶段允许正常缺失。 */
    static ExecutionOutcome Succeeded(
        ExecutionPayload result, std::string message = {}, std::optional<ExecutionReceipt> receipt = std::nullopt
    );
    /** @brief 建立失败值；code 为 kSucceeded 时抛出 std::invalid_argument。 */
    static ExecutionOutcome Failed(ExecutionCode code, std::string message);
    /** @brief 建立带诊断与外部码的失败值；可能继续只报告事实，不证明真实退出。 */
    static ExecutionOutcome Failed(
        ExecutionCode code, std::string message, std::string diagnostics,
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
    /** @brief 移出成功载荷并清空原载荷；失败返回空 inline，不进行字节重编码。 */
    ExecutionPayload TakeResult() && noexcept;
    /** @brief 移出成功 inline 字节；引用分支误用抛出 std::bad_variant_access。 */
    std::string TakeResultData() &&;
};

/** @brief 校验成功结果与冻结的输出合同及实现回执，并拒绝失败分支中的成功码。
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
