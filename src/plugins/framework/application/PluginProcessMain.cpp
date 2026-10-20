#include "PluginProcessMain.h"

#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "HostProcessExitGuard.h"
#include "infra/config/YamlReader.h"
#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"
#include "infra/process/StartupReadiness.h"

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

int RunPluginProcess(PluginProcessOptions options, PluginCreator creator, const std::string& logFile)
{
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    process::StartupReadiness readiness;
    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    constexpr std::uint64_t kRpcMaxBodyBytes = 512ULL * 1024 * 1024;
    brpc::FLAGS_max_body_size = kRpcMaxBodyBytes;
    const auto logging = options.logging;
    int exitCode = 0;
    {
        PluginHostApp app(std::move(options), std::move(creator));
        log::Init(logging, logFile);
        // 初始加载失败也可能产生在途借用，启动之前即挂接独立退出保障。
        HostProcessExitGuard exitGuard(app.ShutdownSignal());
        try {
            std::string error;
            if (!app.Start(error)) {
                ERRLOG("插件启动失败：%s", error.c_str());
                exitCode = 1;
            } else if (readiness.Enabled() && !app.WaitForReady(readyDeadline, [] { return brpc::IsAskedToQuit(); })) {
                ERRLOG("插件未在启动期限内完成登记，或启动已被中断");
                exitCode = brpc::IsAskedToQuit() ? 0 : 1;
            } else {
                if (!brpc::IsAskedToQuit()) {
                    readiness.Notify();
                }
                const auto status = app.Status();
                if (status) {
                    INFOLOG(
                        "插件已启动：plugin_id=%s version=%s instance_id=%s",
                        status->advertisement.contract.release.pluginId.c_str(),
                        status->advertisement.contract.release.version.c_str(), status->instanceId.c_str()
                    );
                }
                if (!app.RunUntilAskedToQuit()) {
                    exitCode = 2;
                }
            }
        } catch (const std::exception& error) {
            ERRLOG("插件启动观察或运行异常：%s", error.what());
            exitCode = 1;
        } catch (...) {
            ERRLOG("插件启动观察或运行发生未知异常");
            exitCode = 1;
        }
        // 即使就绪管道失败或装配回滚未排空，也在独立退出保障仍有效时完成停止。
        if (!app.Stop()) {
            HostProcessExitGuard::Fail();
        }
    }
    log::Shutdown();
    return exitCode;
}
}  // namespace dcp::plugin
