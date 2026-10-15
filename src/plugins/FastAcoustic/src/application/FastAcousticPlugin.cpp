#include "FastAcousticPlugin/FastAcousticPlugin.h"

#include <memory>
#include <utility>

#include "FastAcousticConfiguration.h"
#include "execution/FastAcousticExecutor.h"
#include "execution/FastAcousticResult.h"
#include "plugins/framework/application/PluginHostApp.h"

namespace dcp::plugin {
PluginDefinition FastAcousticDescriptor(std::string digest)
{
    PluginDefinition descriptor;
    std::string version = DCP_FAST_ACOUSTIC_PLUGIN_VERSION;
    if (!digest.empty()) {
        // 同一工程版本的不同二进制也是不同发布，保留数据库中的旧摘要绑定。
        version += "+sha256." + digest;
    }
    descriptor.release = {"dcp.acoustic", std::move(version), std::move(digest)};
    descriptor.displayName = "Bellhop 已准备断面";
    descriptor.operations = {
        {std::string(fast_acoustic_plugin::kFastAcousticOperation), PayloadEncoding::kJson, PayloadEncoding::kBinary,
         PluginOperationKind::kCompute, PluginOperationVisibility::kPublic}
    };
    descriptor.limits = {
        1, 63, 64 * 1024 * 1024, fast_acoustic_plugin::kMaxFastAcousticInputBytes, fast_acoustic::kMaxFieldResultBytes
    };
    return descriptor;
}

LoadedPlugin CreateFastAcousticPlugin(PluginDefinition descriptor, FastAcousticConfiguration configuration)
{
    auto executor = std::make_unique<FastAcousticExecutor>(std::move(configuration));
    auto* ownedExecutor = executor.get();
    return LoadedPlugin{
        std::move(descriptor),
        std::move(executor),
        {},
        [ownedExecutor](std::chrono::steady_clock::time_point deadline) { return ownedExecutor->Drain(deadline); }
    };
}
}  // namespace dcp::plugin
