#include "PluginProcessMain.h"

#include <csignal>
#include <cstdint>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "HostProcessExitGuard.h"
#include "infra/config/YamlReader.h"
#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"

namespace dcp::plugin {
void ApplyPluginProcessConfig(
    const std::string& config, std::initializer_list<const char*> processFlags, std::string& pluginDb,
    std::string& logFile
)
{
    if (config.empty()) {
        return;
    }
    for (const auto* name : processFlags) {
        if (!gflags::GetCommandLineFlagInfoOrDie(name).is_default) {
            throw std::invalid_argument("config 与单独的公共启动参数不能混用；请在实例 YAML 中修改");
        }
    }
    const YamlReader reader(config);
    if (gflags::GetCommandLineFlagInfoOrDie("plugin_db").is_default) {
        reader.Fill("plugin_db", pluginDb);
    }
    if (gflags::GetCommandLineFlagInfoOrDie("log_file").is_default) {
        reader.Fill("log_file", logFile);
    }
}

int RunPluginProcess(PluginProcessOptions options, PluginLoader loader, const std::string& logFile)
{
    constexpr std::uint64_t kRpcMaxBodyBytes = 512ULL * 1024 * 1024;
    brpc::FLAGS_max_body_size = kRpcMaxBodyBytes;
    log::Init(options.logging, logFile);
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    int exitCode = 0;
    {
        PluginHostApp app(std::move(options), std::move(loader));
        // 初始加载失败也可能产生在途借用，启动之前即挂接独立退出保障。
        HostProcessExitGuard exitGuard(app.ShutdownSignal());
        std::string error;
        if (!app.Start(error)) {
            ERRLOG("插件启动失败：%s", error.c_str());
            exitCode = 1;
        } else {
            const auto status = app.Status();
            if (status) {
                INFOLOG(
                    "插件已启动：plugin_id=%s version=%s instance_id=%s", status->descriptor.release.pluginId.c_str(),
                    status->descriptor.release.version.c_str(), status->instanceId.c_str()
                );
            }
            if (!app.RunUntilAskedToQuit()) {
                exitCode = 2;
            }
            if (!app.Stop()) {
                HostProcessExitGuard::Fail();
            }
        }
    }
    log::Shutdown();
    return exitCode;
}
}  // namespace dcp::plugin
