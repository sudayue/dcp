/**
 * @file ExecutionContract.cpp
 * @brief 跨 Master、Worker 与 Plugin 的统一内部执行合同实现
 */

#include "ExecutionContract.h"

#include <stdexcept>
#include <utility>

#include "common/Protocol/ProtocolValidation.h"

namespace dcp::execution_contract {

RouteKey::RouteKey(std::string value) : m_value(std::move(value)) {}

std::optional<RouteKey> RouteKey::Parse(std::string_view value)
{
    if (!IsValidRouteKey(value)) {
        return std::nullopt;
    }
    return RouteKey(std::string(value));
}

RouteKey RouteKey::FromPluginKey(const PluginKey& key)
{
    if (!IsValidPluginKey(key)) {
        throw std::invalid_argument("PluginKey 非法，无法生成 route_key");
    }

    std::string value(PluginTypeName(key.type));
    value.push_back('/');
    if (!key.subtype.empty()) {
        value.append(key.subtype);
        value.push_back('/');
    }
    value.append(std::to_string(key.id));
    return RouteKey(std::move(value));
}

const std::string& RouteKey::Value() const noexcept
{
    return m_value;
}

bool operator==(const RouteKey& left, const RouteKey& right) noexcept
{
    return left.m_value == right.m_value;
}

bool operator<(const RouteKey& left, const RouteKey& right) noexcept
{
    return left.m_value < right.m_value;
}

ExecutionOutcome::ExecutionOutcome(ExecutionCode code, std::string resultJson, std::string message)
    : m_code(code), m_resultJson(std::move(resultJson)), m_message(std::move(message))
{
}

ExecutionOutcome ExecutionOutcome::Succeeded(std::string resultJson, std::string message)
{
    return ExecutionOutcome(ExecutionCode::kSucceeded, std::move(resultJson), std::move(message));
}

ExecutionOutcome ExecutionOutcome::Failed(ExecutionCode code, std::string message)
{
    if (code == ExecutionCode::kSucceeded) {
        throw std::invalid_argument("失败结果不能使用成功状态码");
    }
    return ExecutionOutcome(code, {}, std::move(message));
}

ExecutionOutcome ExecutionOutcome::Failed(ExecutionCode code, std::string message, std::string resultData)
{
    if (code == ExecutionCode::kSucceeded) {
        throw std::invalid_argument("失败结果不能使用成功状态码");
    }
    return ExecutionOutcome(code, std::move(resultData), std::move(message));
}

ExecutionCode ExecutionOutcome::Code() const noexcept
{
    return m_code;
}

bool ExecutionOutcome::IsSucceeded() const noexcept
{
    return m_code == ExecutionCode::kSucceeded;
}

const std::string& ExecutionOutcome::ResultJson() const noexcept
{
    return m_resultJson;
}

std::string ExecutionOutcome::TakeResultJson() && noexcept
{
    return std::move(m_resultJson);
}

const std::string& ExecutionOutcome::Message() const noexcept
{
    return m_message;
}

}  // namespace dcp::execution_contract
