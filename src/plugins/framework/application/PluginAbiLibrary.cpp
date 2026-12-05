#include "PluginAbiLibrary.h"

#include <format>
#include <limits>
#include <stdexcept>

#include <dlfcn.h>
#include <nlohmann/json.hpp>

namespace dcp::plugin {
namespace fs = std::filesystem;
using nlohmann::json;

AbiPluginInstance::~AbiPluginInstance()
{
    if (handle) {
        api.destroy(handle);
    }
}

void AbiPluginInstance::CloseLibrary(void* handle) noexcept
{
    dlclose(handle);
}

dcp_plugin_bytes Borrow(std::string_view text)
{
    return {text.data(), text.size()};
}

std::string_view View(dcp_plugin_bytes text)
{
    if (text.size == 0) {
        return {};
    }
    if (!text.data || text.size > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("插件返回无效的 ABI 字节范围");
    }
    return {text.data, static_cast<std::size_t>(text.size)};
}

void AbiMessage::Log(PluginLogLevel level, std::string_view bytes) const
{
    LogPlugin(level, [&] {
        return request && context ? std::format(
                                        "{} request_id={} task_id={} root_task_id={}", bytes, request->requestId,
                                        context->TaskId(), context->RootTaskId()
                                    )
                                  : std::string(bytes);
    });
}

void AbiMessage::Emit(void* user, uint32_t kind, dcp_plugin_bytes value) noexcept
{
    auto& self = *static_cast<AbiMessage*>(user);
    try {
        const auto bytes = View(value).substr(0, 64 * 1024);
        switch (kind) {
            case DCP_PLUGIN_MESSAGE:
                self.text.assign(bytes);
                break;
            case DCP_PLUGIN_DIAGNOSTICS:
                self.diagnostics.assign(bytes);
                break;
            case DCP_PLUGIN_LOG_INFO:
                self.Log(PluginLogLevel::kInfo, bytes);
                break;
            case DCP_PLUGIN_LOG_WARNING:
                self.Log(PluginLogLevel::kWarning, bytes);
                break;
            case DCP_PLUGIN_LOG_ERROR:
                self.Log(PluginLogLevel::kError, bytes);
                break;
            default:
                self.invalid = true;
                break;
        }
    } catch (...) {
        self.invalid = true;
    }
}

std::shared_ptr<AbiPluginInstance> LoadAbiPlugin(const fs::path& path, const std::string& configuration)
{
    auto instance = std::make_shared<AbiPluginInstance>();
    void* library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        throw std::runtime_error("无法加载插件：" + std::string(dlerror()));
    }
    instance->library.reset(library);
    const auto entry = reinterpret_cast<dcp_plugin_entry_fn>(dlsym(library, "dcp_plugin_entry_v1"));
    auto& api = instance->api;
    api.struct_size = sizeof(api);
    if (!entry || entry(&api) != DCP_PLUGIN_OK || api.struct_size < DCP_PLUGIN_API_V1_SIZE || !api.create ||
        !api.describe || !api.initialize || !api.execute || !api.drain || !api.destroy) {
        throw std::invalid_argument("插件缺少兼容的 ABI v1 函数表");
    }
    const bool hasFirst = api.struct_size >= DCP_PLUGIN_FIELD_END(dcp_plugin_api, open_input) && api.open_input;
    const bool hasLast = api.struct_size >= DCP_PLUGIN_FIELD_END(dcp_plugin_api, close_input) && api.close_input;
    if (hasFirst != hasLast) {
        throw std::invalid_argument("插件提供了不完整的 ABI 输入函数表");
    }
    if (!hasFirst) {
        api.open_input = nullptr;
        api.close_input = nullptr;
    }
    AbiMessage message;
    if (api.create(Borrow(configuration), &instance->handle, AbiMessage::Emit, &message) != DCP_PLUGIN_OK ||
        !instance->handle || message.invalid) {
        throw std::runtime_error("插件实例创建失败：" + message.text);
    }
    return instance;
}

json DescribeAbiPlugin(const AbiPluginInstance& instance)
{
    struct Description
    {
        AbiMessage message;
        std::string document;
        bool delivered = false;

        static void Emit(void* user, uint32_t kind, dcp_plugin_bytes bytes) noexcept
        {
            auto& description = *static_cast<Description*>(user);
            if (kind != DCP_PLUGIN_DESCRIPTION) {
                AbiMessage::Emit(&description.message, kind, bytes);
                return;
            }
            constexpr std::size_t kMaxDescriptionBytes = 1024 * 1024;
            if (description.delivered || bytes.size > kMaxDescriptionBytes) {
                description.message.invalid = true;
                return;
            }
            try {
                description.document.assign(View(bytes));
                description.delivered = true;
            } catch (...) {
                description.message.invalid = true;
            }
        }
    };
    Description description;
    if (instance.api.describe(instance.handle, Description::Emit, &description) != DCP_PLUGIN_OK ||
        description.message.invalid || !description.delivered) {
        throw std::invalid_argument("插件发布描述失败：" + description.message.text);
    }
    return json::parse(description.document);
}

}  // namespace dcp::plugin
