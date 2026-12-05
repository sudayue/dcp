#ifndef DCP_PLUGIN_FRAMEWORK_APPLICATION_PLUGIN_ABI_LIBRARY_H
#define DCP_PLUGIN_FRAMEWORK_APPLICATION_PLUGIN_ABI_LIBRARY_H

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <dcp/plugin/Abi.h>
#include <nlohmann/json_fwd.hpp>

#include "plugins/framework/api/Plugin.h"

namespace dcp::plugin {
/** @brief 已协商的插件库和实例。释放函数与实例调用期间均保持库加载。 */
struct AbiPluginInstance
{
    std::unique_ptr<void, void (*)(void*)> library{nullptr, CloseLibrary};
    dcp_plugin_api api{};
    dcp_plugin_instance* handle = nullptr;

    ~AbiPluginInstance();
    static void CloseLibrary(void* handle) noexcept;
};
dcp_plugin_bytes Borrow(std::string_view text);
std::string_view View(dcp_plugin_bytes bytes);

/** @brief 复制有界诊断，隔离异常及无效的 C 回调。 */
struct AbiMessage
{
    std::string text;
    std::string diagnostics;
    std::optional<int> externalCode;
    bool invalid = false;
    const ExecutionRequest* request = nullptr;
    const PluginExecutionContext* context = nullptr;

    static void Emit(void* user, uint32_t kind, dcp_plugin_bytes value) noexcept;

private:
    void Log(PluginLogLevel level, std::string_view bytes) const;
};

std::shared_ptr<AbiPluginInstance> LoadAbiPlugin(const std::filesystem::path& path, const std::string& configuration);
nlohmann::json DescribeAbiPlugin(const AbiPluginInstance& instance);
}  // namespace dcp::plugin

#endif
