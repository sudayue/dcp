/** @brief 通过已安装 C ABI 作者合同运行 M1 的正式系统场景。 */
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <dcp/plugin/Abi.h>
#include <nlohmann/json.hpp>
#include <unistd.h>

using Json = nlohmann::json;

struct dcp_plugin_instance
{
    std::string id;
    std::string target;
    std::filesystem::path marker;
    std::filesystem::path release;
    bool cooperative;
};

namespace {
std::string_view View(dcp_plugin_bytes bytes)
{
    return bytes.size ? std::string_view(bytes.data, bytes.size) : std::string_view{};
}
dcp_plugin_bytes Borrow(std::string_view bytes)
{
    return {bytes.data(), bytes.size()};
}

int32_t Create(dcp_plugin_bytes configuration, dcp_plugin_instance** out, dcp_plugin_emit, void*)
{
    try {
        const auto values = Json::parse(View(configuration));
        const auto id = values.at("plugin_id").get<std::string>();
        *out = new dcp_plugin_instance{
            id, values.value("compute_plugin_id", id), values.value("gate_marker", ""),
            values.value("gate_release", ""), !values.value("gate_noncooperative", false)
        };
        return DCP_PLUGIN_OK;
    } catch (...) {
        return DCP_PLUGIN_INVALID_INPUT;
    }
}

int32_t Describe(dcp_plugin_instance* instance, dcp_plugin_emit emit, void* user)
{
    try {
        auto operations = Json::array();
        for (const auto* name : {"data_roundtrip", "nested_sum", "calculate", "double"}) {
            operations.push_back(
                {{"name", name}, {"input_encoding", "json"}, {"output_encoding", "json"}, {"output_encodings", {"json"}}
                }
            );
        }
        const auto json = Json{
            {"plugin_id", instance->id},
            {"display_name", "M1 系统 ABI 夹具"},
            {"version", "1.0.0"},
            {"operations", std::move(operations)},
            {"limits",
             {{"max_running", 1},
              {"max_queued", 64},
              {"max_queued_size", 64 * 1024 * 1024},
              {"max_input_size", 16 * 1024 * 1024},
              {"max_result_size", 32 * 1024 * 1024}}}
        }.dump();
        emit(user, DCP_PLUGIN_DESCRIPTION, Borrow(json));
        return DCP_PLUGIN_OK;
    } catch (...) {
        return DCP_PLUGIN_INTERNAL;
    }
}

Json Trace(const dcp_plugin_workflow& session)
{
    return {
        {"root", View(session.root_task_id)},
        {"task", View(session.task_id)},
        {"request_id", View(session.request_id)},
        {"pid", getpid()}
    };
}

struct Calls
{
    std::vector<Json> parameters;
    std::vector<Json> results;
    std::string current;
    uint32_t failure = DCP_PLUGIN_CHILD_SUCCEEDED;

    static int32_t Prepare(void* user, uint64_t index, dcp_plugin_bytes* output) noexcept
    {
        try {
            auto& self = *static_cast<Calls*>(user);
            self.current = self.parameters.at(index).dump();
            *output = Borrow(self.current);
            return DCP_PLUGIN_OK;
        } catch (...) {
            return DCP_PLUGIN_INTERNAL;
        }
    }
    static int32_t Consume(void* user, uint64_t index, const dcp_plugin_child_result* child) noexcept
    {
        try {
            auto& self = *static_cast<Calls*>(user);
            if (child->code != DCP_PLUGIN_CHILD_SUCCEEDED) {
                if (self.failure == DCP_PLUGIN_CHILD_SUCCEEDED || self.failure == DCP_PLUGIN_CHILD_CANCELLED) {
                    self.failure = child->code;
                }
                return DCP_PLUGIN_OK;
            }
            auto response = Json::parse(View(child->output));
            response["receipt"] = {
                {"plugin_id", View(child->plugin_id)},
                {"version", View(child->version)},
                {"operation", View(child->operation)},
                {"plugin_instance_id", View(child->instance_id)}
            };
            self.results.at(index) = std::move(response);
            return DCP_PLUGIN_OK;
        } catch (...) {
            return DCP_PLUGIN_INTERNAL;
        }
    }
};

int32_t Invoke(const dcp_plugin_call& call, std::string_view target, std::string_view operation, Calls& calls)
{
    calls.results.resize(calls.parameters.size());
    const auto window = calls.parameters.size() == 1 ? 1U : 4U;
    const dcp_plugin_children children{Borrow(target), Borrow(operation),       calls.parameters.size(),
                                       window,         DCP_PLUGIN_STOP_PENDING, &calls,
                                       Calls::Prepare, Calls::Consume};
    const auto status = call.workflow->invoke(call.user, &children);
    if (status != DCP_PLUGIN_OK) {
        return status;
    }
    return calls.failure == DCP_PLUGIN_CHILD_SUCCEEDED ? DCP_PLUGIN_OK : DCP_PLUGIN_UNAVAILABLE;
}

int32_t Compute(const dcp_plugin_instance& instance, const dcp_plugin_call& call, Json input, Json& output)
{
    const auto operation = View(call.operation);
    if (operation == "double") {
        const auto value = input.is_object() ? input.at("value").get<int>() : input.get<int>();
        if (value < -1000000 || value > 1000000) {
            return DCP_PLUGIN_INVALID_INPUT;
        }
        auto trace = Trace(*call.workflow);
        if (value == 900001 && !instance.marker.empty()) {
            auto running = trace;
            running["input"] = value;
            const auto temporary = instance.marker.string() + ".tmp";
            {
                std::ofstream marker(temporary);
                marker << running.dump();
                if (!marker) {
                    return DCP_PLUGIN_INTERNAL;
                }
            }
            std::filesystem::rename(temporary, instance.marker);
            while (!std::filesystem::exists(instance.release)) {
                if (instance.cooperative && call.should_stop(call.user)) {
                    return DCP_PLUGIN_STOPPED;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        output = {{"value", value * 2}, {"trace", std::move(trace)}};
        if (input.is_object()) {
            output["padding"] = std::move(input.at("padding"));
        }
        return DCP_PLUGIN_OK;
    }

    if (input.is_object() && input.contains("levels")) {
        const auto levels = input.at("levels").get<int>();
        if (levels < 1 || levels > 16) {
            return DCP_PLUGIN_INVALID_INPUT;
        }
        if (levels > 1) {
            input["levels"] = levels - 1;
            Calls nested;
            nested.parameters.push_back(std::move(input));
            auto status = Invoke(call, instance.id, "nested_sum", nested);
            if (status == DCP_PLUGIN_OK) {
                output = std::move(nested.results.front());
                output.erase("receipt");
                output["ancestors"].push_back(output["workflow"]);
                output["workflow"] = Trace(*call.workflow);
            }
            return status;
        }
        input = Json(input.at("numbers"));
    }
    std::string padding;
    if (input.is_object() && input.contains("padding")) {
        padding = input.at("padding").get<std::string>();
        input = Json(input.at("numbers"));
    }
    Calls calls;
    for (const auto value : input.get<std::vector<int>>()) {
        calls.parameters.push_back(padding.empty() ? Json(value) : Json{{"value", value}, {"padding", padding}});
    }
    const dcp_plugin_progress progress{Borrow("Calling"), 0, calls.parameters.size()};
    if (call.workflow->progress(call.user, &progress) != DCP_PLUGIN_OK) {
        return DCP_PLUGIN_INTERNAL;
    }
    const auto status = Invoke(call, instance.target, "double", calls);
    if (status != DCP_PLUGIN_OK) {
        return status;
    }
    int sum = 0;
    for (const auto& child : calls.results) {
        sum += child.at("value").get<int>();
    }
    output = {
        {"sum", sum},
        {"children", std::move(calls.results)},
        {"workflow", Trace(*call.workflow)},
        {"ancestors", Json::array()}
    };
    return DCP_PLUGIN_OK;
}

int32_t Execute(dcp_plugin_instance* instance, const dcp_plugin_call* call, dcp_plugin_buffer* output)
{
    try {
        if (call->struct_size < DCP_PLUGIN_FIELD_END(dcp_plugin_call, workflow) || !call->workflow) {
            return DCP_PLUGIN_UNAVAILABLE;
        }
        auto input = Json::parse(View(call->input));
        call->release_input(call->user);
        Json result;
        const auto status = Compute(*instance, *call, std::move(input), result);
        if (status != DCP_PLUGIN_OK) {
            call->emit(call->user, DCP_PLUGIN_MESSAGE, Borrow("M1 执行或子调用失败"));
            return status;
        }
        auto bytes = std::make_unique<std::string>(result.dump());
        *output = {Borrow(*bytes), bytes.get(), [](void* owner) { delete static_cast<std::string*>(owner); }};
        bytes.release();
        return DCP_PLUGIN_OK;
    } catch (...) {
        return DCP_PLUGIN_INTERNAL;
    }
}
}  // namespace

extern "C" int32_t dcp_plugin_entry_v1(dcp_plugin_api* api)
{
    dcp_plugin_api provided{};
    provided.struct_size = sizeof(provided);
    provided.create = Create;
    provided.describe = Describe;
    provided.initialize = [](dcp_plugin_instance*, uint64_t, dcp_plugin_emit, void*) -> int32_t {
        return DCP_PLUGIN_OK;
    };
    provided.execute = Execute;
    provided.drain = [](dcp_plugin_instance*, uint64_t) -> int32_t { return DCP_PLUGIN_OK; };
    provided.destroy = [](dcp_plugin_instance* instance) { delete instance; };
    return dcp_plugin_publish_api(api, &provided);
}
