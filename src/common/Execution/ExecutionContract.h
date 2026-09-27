/**
 * @file ExecutionContract.h
 * @brief 跨 Master、Worker 与 Plugin 的统一内部执行合同
 */

#ifndef DCP_COMMON_EXECUTION_EXECUTION_CONTRACT_H
#define DCP_COMMON_EXECUTION_EXECUTION_CONTRACT_H

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "common/Plugin/PluginIdentity.h"

namespace dcp::execution_contract {

/** @brief 已校验的执行路由键 */
class RouteKey final
{
public:
    /**
     * @brief 从协议文本解析路由键
     * @param value 待解析文本
     * @return 合法路由键；非法时返回空
     */
    static std::optional<RouteKey> Parse(std::string_view value);

    /**
     * @brief 从 Plugin 逻辑身份生成路由键
     * @param key Plugin 逻辑身份
     * @return 已校验路由键
     * @throws std::invalid_argument 当 PluginKey 非法时
     */
    static RouteKey FromPluginKey(const PluginKey& key);

    /** @brief 返回稳定路由文本 */
    const std::string& Value() const noexcept;

    friend bool operator==(const RouteKey& left, const RouteKey& right) noexcept;
    friend bool operator<(const RouteKey& left, const RouteKey& right) noexcept;

private:
    explicit RouteKey(std::string value);

    std::string m_value;
};

/** @brief 一次内部执行命令 */
struct ExecutionCommand
{
    RouteKey target;
    std::string payloadJson;
};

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
};

/** @brief 保证成功载荷与失败状态互斥的执行结果 */
class ExecutionOutcome final
{
public:
    /** @brief 构造成功结果 */
    static ExecutionOutcome Succeeded(std::string resultJson, std::string message = {});

    /**
     * @brief 构造失败结果
     * @throws std::invalid_argument 当 code 为 kSucceeded 时
     */
    static ExecutionOutcome Failed(ExecutionCode code, std::string message);

    /**
     * @brief 构造失败结果并携带失败结果载荷（如模型产出的诊断/部分结果）
     * @throws std::invalid_argument 当 code 为 kSucceeded 时
     */
    static ExecutionOutcome Failed(ExecutionCode code, std::string message, std::string resultData);

    /** @brief 返回执行结果码 */
    ExecutionCode Code() const noexcept;

    /** @brief 判断执行是否成功 */
    bool IsSucceeded() const noexcept;

    /** @brief 返回成功结果 JSON；失败时恒为空 */
    const std::string& ResultJson() const noexcept;

    /** @brief 取走成功结果 JSON 的所有权（移动后本对象结果为空）；用于零拷贝透传 */
    std::string TakeResultJson() && noexcept;

    /** @brief 返回执行结果说明 */
    const std::string& Message() const noexcept;

private:
    ExecutionOutcome(ExecutionCode code, std::string resultJson, std::string message);

    ExecutionCode m_code;
    std::string m_resultJson;
    std::string m_message;
};

/**
 * @brief 单次计算的完成通知；允许在发起函数返回前执行
 * @note 必须非空且只交付一次；正常失败通过结果交付，接纳后不得再向调用者抛异常。
 *       完成函数不得抛异常，也不得同步等待自身所在服务停止。
 */
using ExecutionDone = std::function<void(ExecutionOutcome)>;

}  // namespace dcp::execution_contract

#endif  // DCP_COMMON_EXECUTION_EXECUTION_CONTRACT_H
