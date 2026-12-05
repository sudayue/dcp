#ifndef DCP_TEST_PLUGINS_FRAMEWORK_ABI_TEST_FIXTURE_H
#define DCP_TEST_PLUGINS_FRAMEWORK_ABI_TEST_FIXTURE_H

#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "plugins/framework/execution/AbiPlugin.h"
#include "plugins/framework/execution/PluginAbiLibrary.h"

namespace dcp::plugin::test_fixture {
using AbiExecute = std::function<int32_t(const dcp_plugin_call&, dcp_plugin_buffer&)>;

struct AbiTestCallbacks
{
    AbiExecute execute;
    std::function<int32_t(uint64_t, dcp_plugin_emit, void*)> initialize;
    std::function<int32_t(uint64_t)> drain;
    std::function<void()> destroy;
};

inline int32_t ReturnBytes(dcp_plugin_buffer& output, std::string text)
{
    auto body = std::make_unique<std::string>(std::move(text));
    output = {Borrow(*body), body.get(), [](void* owner) { delete static_cast<std::string*>(owner); }};
    body.release();
    return DCP_PLUGIN_OK;
}

/** @brief 直接用 C 函数表运行夹具，回调捕获与 ABI 代次同寿命。 */
inline std::shared_ptr<AbiPlugin> MakeAbiPlugin(PluginAdvertisement publication, AbiTestCallbacks callbacks)
{
    auto instance = std::make_shared<AbiPluginInstance>();
    instance->api.struct_size = sizeof(dcp_plugin_api);
    instance->api.initialize = [](dcp_plugin_instance* state, uint64_t activity, dcp_plugin_emit emit, void* user) {
        const auto& initialize = reinterpret_cast<AbiTestCallbacks*>(state)->initialize;
        return initialize ? initialize(activity, emit, user) : static_cast<int32_t>(DCP_PLUGIN_OK);
    };
    instance->api.execute = [](dcp_plugin_instance* state, const dcp_plugin_call* call, dcp_plugin_buffer* output) {
        try {
            return reinterpret_cast<AbiTestCallbacks*>(state)->execute(*call, *output);
        } catch (const std::exception& error) {
            call->emit(call->user, DCP_PLUGIN_MESSAGE, Borrow(error.what()));
            return static_cast<int32_t>(DCP_PLUGIN_FAILED);
        } catch (...) {
            return static_cast<int32_t>(DCP_PLUGIN_INTERNAL);
        }
    };
    instance->api.drain = [](dcp_plugin_instance* state, uint64_t remainingNs) {
        const auto& drain = reinterpret_cast<AbiTestCallbacks*>(state)->drain;
        return drain ? drain(remainingNs) : static_cast<int32_t>(DCP_PLUGIN_OK);
    };
    instance->api.destroy = [](dcp_plugin_instance* state) {
        const std::unique_ptr<AbiTestCallbacks> callbacks(reinterpret_cast<AbiTestCallbacks*>(state));
        if (callbacks->destroy) {
            callbacks->destroy();
        }
    };
    instance->handle = reinterpret_cast<dcp_plugin_instance*>(new AbiTestCallbacks(std::move(callbacks)));
    return std::make_shared<AbiPlugin>(
        std::move(instance),
        PluginPublication(
            std::move(publication.contract), std::move(publication.displayName), publication.publishedLimits
        )
    );
}
inline std::shared_ptr<AbiPlugin> MakeAbiPlugin(PluginAdvertisement publication, AbiExecute execute)
{
    AbiTestCallbacks callbacks;
    callbacks.execute = std::move(execute);
    return MakeAbiPlugin(std::move(publication), std::move(callbacks));
}
}  // namespace dcp::plugin::test_fixture

#endif
