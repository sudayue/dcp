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
    if (context.stopRequested && context.stopRequested()) {
        throw JsonInputError(ExecutionCode::kCancelled, "JSON 解析已取消");
    }
}

/** SAX 不建立 DOM；预留覆盖容器扩容、map 节点、字符串副本与 parser 栈。 */
class JsonMemoryPreflight final : public nlohmann::json_sax<nlohmann::json>
{
public:
    JsonMemoryPreflight(std::size_t maximum, const PluginExecutionContext& context)
        : m_maximum(maximum)
        , m_context(context)
    {
        Reserve(256);
    }

    std::size_t ReservedBytes() const noexcept { return m_reserved; }

    bool null() override { return AddNode(); }
    bool boolean(bool) override { return AddNode(); }
    bool number_integer(number_integer_t) override { return AddNode(); }
    bool number_unsigned(number_unsigned_t) override { return AddNode(); }
    bool number_float(number_float_t, const string_t&) override { return AddNode(); }
    bool string(string_t& value) override { return AddString(value); }
    bool binary(binary_t&) override
    {
        throw JsonInputError(ExecutionCode::kInvalidArgument, "JSON 不支持 binary 节点");
    }
    bool start_object(std::size_t) override { return StartContainer(); }
    bool key(string_t& value) override { return AddString(value); }
    bool end_object() override
    {
        --m_depth;
        return true;
    }
    bool start_array(std::size_t) override { return StartContainer(); }
    bool end_array() override
    {
        --m_depth;
        return true;
    }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override
    {
        throw JsonInputError(ExecutionCode::kInvalidArgument, "JSON 语法错误");
    }

private:
    void Reserve(std::size_t bytes)
    {
        if ((++m_events % 1024) == 0) {
            CheckStop(m_context);
        }
        if (bytes > m_maximum - m_reserved) {
            throw JsonInputError(ExecutionCode::kUnavailable, "JSON 的 DOM 预留超过工作额度");
        }
        m_reserved += bytes;
    }
    bool AddNode()
    {
        // 128 字节覆盖 JSON 值、map 节点和数组几何扩容，同时保留 parser 栈余量。
        Reserve(128);
        return true;
    }
    bool AddString(const string_t& value)
    {
        AddNode();
        if (value.size() > (m_maximum - m_reserved) / 2) {
            throw JsonInputError(ExecutionCode::kUnavailable, "JSON 字符串预留超过工作额度");
        }
        Reserve(value.size() * 2);
        return true;
    }
    bool StartContainer()
    {
        if (++m_depth > 64) {
            throw JsonInputError(ExecutionCode::kInvalidArgument, "JSON 嵌套层数超过 64");
        }
        return AddNode();
    }

    std::size_t m_maximum;
    const PluginExecutionContext& m_context;
    std::size_t m_events = 0;
    std::size_t m_reserved = 0;
    std::size_t m_depth = 0;
};
}  // namespace

JsonInputError::JsonInputError(execution_contract::ExecutionCode code, const std::string& message)
    : std::runtime_error(message)
    , code(code)
{
}

ParsedJsonInput ParseJsonInput(std::string_view input, std::size_t maxDomBytes, const PluginExecutionContext& context)
{
    CheckStop(context);
    try {
        JsonMemoryPreflight preflight(maxDomBytes, context);
        if (!nlohmann::json::sax_parse(input.begin(), input.end(), &preflight)) {
            throw JsonInputError(ExecutionCode::kInvalidArgument, "JSON 预检失败");
        }
        CheckStop(context);
        std::size_t parseEvents = 0;
        auto value =
            nlohmann::json::parse(input.begin(), input.end(), [&](int, nlohmann::json::parse_event_t, nlohmann::json&) {
                if ((++parseEvents % 1024) == 0) {
                    CheckStop(context);
                }
                return true;
            });
        CheckStop(context);
        return {std::move(value), preflight.ReservedBytes()};
    } catch (const nlohmann::json::exception& error) {
        throw JsonInputError(ExecutionCode::kInvalidArgument, std::string("JSON 解析失败：") + error.what());
    } catch (const std::bad_alloc&) {
        throw JsonInputError(ExecutionCode::kUnavailable, "JSON 内存分配失败");
    }
}
}  // namespace dcp::plugin
