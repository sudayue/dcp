#include <dcp/plugin/Abi.h>

#if DCP_TEST_ABI_VARIANT == 0
extern "C" int DcpAbiFixtureWithoutEntry()
{
    return 0;
}
#else
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct dcp_plugin_instance
{
};

namespace {
std::uint64_t released = 0;
std::uint64_t destroyed = 0;
void (*onRelease)() = nullptr;

int32_t Describe(dcp_plugin_instance*, dcp_plugin_emit emit, void* user, uint32_t kind)
{
    std::string description =
        R"({"plugin_id":"test.abi","display_name":"ABI 夹具","version":"1.0.0","operations":[{"name":"echo","input_encoding":"binary","output_encoding":"binary","output_encodings":["binary"]}],"limits":{"max_running":2,"max_queued":2,"max_queued_size":1024,"max_input_size":1024,"max_result_size":512},"host":{"threads_per_execution":3,"default_timeout_s":17,"snapshot":true,"instance_overridable":false},"metadata":")";
    description.append(70000, 'x');
    description += R"("})";
    emit(user, kind, {description.data(), description.size()});
    return DCP_PLUGIN_OK;
}

int32_t Execute(dcp_plugin_instance*, const dcp_plugin_call* call, dcp_plugin_buffer* result)
{
    const std::string_view operation(call->operation.data, call->operation.size);
    if (operation == "unknown") {
        call->emit(call->user, 65535, {});
    }
    if (operation == "stopped") {
        return DCP_PLUGIN_STOPPED;
    }
    std::string bytes;
    if (operation == "echo" && call->input.size != 0) {
        bytes.assign(call->input.data, call->input.size);
    } else {
        bytes.assign(320, 'x');
    }
    auto owner = std::make_unique<std::string>(std::move(bytes));
    *result = {{operation == "bad_data" ? nullptr : owner->data(), owner->size()}, owner.get(), [](void* raw) {
                   ++released;
                   if (onRelease) {
                       onRelease();
                   }
                   delete static_cast<std::string*>(raw);
               }};
    owner.release();
    return operation == "failed" ? DCP_PLUGIN_FAILED : DCP_PLUGIN_OK;
}

int32_t OpenInput(uint64_t size, uint32_t mode, dcp_plugin_input* input)
{
    auto bytes = std::make_unique<std::string>();
    if (mode == DCP_PLUGIN_INPUT_RESTORE || size == 3) {
        bytes->resize(size);
        *input = {bytes.get(), bytes->data(), nullptr};
    } else {
        bytes->reserve(size);
        *input = {bytes.get(), nullptr, [](void* raw, dcp_plugin_bytes chunk, dcp_plugin_bytes* view) -> int32_t {
                      auto& buffer = *static_cast<std::string*>(raw);
                      buffer.append(chunk.data, chunk.size);
                      *view = {buffer.data(), buffer.size()};
                      return DCP_PLUGIN_OK;
                  }};
    }
    bytes.release();
    return DCP_PLUGIN_OK;
}
}  // namespace

extern "C" std::uint64_t DcpAbiFixtureReleased()
{
    return released;
}

extern "C" std::uint64_t DcpAbiFixtureDestroyed()
{
    return destroyed;
}

extern "C" void DcpAbiFixtureOnRelease(void (*callback)())
{
    onRelease = callback;
}

extern "C" int32_t dcp_plugin_entry_v1(dcp_plugin_api* api)
{
    dcp_plugin_api table{};
    table.struct_size = DCP_TEST_ABI_VARIANT == 1 ? static_cast<uint32_t>(DCP_PLUGIN_API_V1_SIZE) : sizeof(table);
    table.create = [](dcp_plugin_bytes, dcp_plugin_instance** out, dcp_plugin_emit, void*) -> int32_t {
        *out = new dcp_plugin_instance;
        return DCP_PLUGIN_OK;
    };
    table.describe = [](dcp_plugin_instance* instance, dcp_plugin_emit emit, void* user) {
        return Describe(instance, emit, user, DCP_PLUGIN_DESCRIPTION);
    };
    table.initialize = [](dcp_plugin_instance*, uint64_t, dcp_plugin_emit, void*) -> int32_t { return DCP_PLUGIN_OK; };
    table.execute = Execute;
    table.drain = [](dcp_plugin_instance*, uint64_t) -> int32_t { return DCP_PLUGIN_OK; };
    table.destroy = [](dcp_plugin_instance* instance) {
        ++destroyed;
        delete instance;
    };
    table.open_input = OpenInput;
    if (DCP_TEST_ABI_VARIANT != 2) {
        table.close_input = [](void* owner) { delete static_cast<std::string*>(owner); };
    }
    return dcp_plugin_publish_api(api, &table);
}
#endif
