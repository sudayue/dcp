#include "JsonInput.h"

#include <chrono>
#include <utility>

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;

void CheckStop(const PluginExecutionContext& context)
{
    if (std::chrono::steady_clock::now() >= context.deadline) {
        throw JsonInputError(ExecutionCode::kTimeout, "JSON 解析已超过期限");
    }
    if (context.StopRequested()) {
        throw JsonInputError(ExecutionCode::kCancelled, "JSON 解析已取消");
    }
}
}  // namespace

JsonInputError::JsonInputError(execution_contract::ExecutionCode code, const std::string& message)
    : std::runtime_error(message)
    , code(code)
{
}

nlohmann::json ParseJsonInput(std::string_view input, const PluginExecutionContext& context)
{
    CheckStop(context);
    try {
        std::size_t parseEvents = 0;
        auto value = nlohmann::json::parse(
            input.begin(), input.end(),
            [&](int depth, nlohmann::json::parse_event_t event, nlohmann::json&) {
                if ((event == nlohmann::json::parse_event_t::object_start ||
                     event == nlohmann::json::parse_event_t::array_start) &&
                    depth >= 64) {
                    throw JsonInputError(ExecutionCode::kInvalidArgument, "JSON 嵌套层数超过 64");
                }
                if ((++parseEvents % 1024) == 0) {
                    CheckStop(context);
                }
                return true;
            }
        );
        CheckStop(context);
        return value;
    } catch (const nlohmann::json::exception& error) {
        throw JsonInputError(ExecutionCode::kInvalidArgument, std::string("JSON 解析失败：") + error.what());
    } catch (const std::bad_alloc&) {
        throw JsonInputError(ExecutionCode::kUnavailable, "JSON 内存分配失败");
    }
}
}  // namespace dcp::plugin
