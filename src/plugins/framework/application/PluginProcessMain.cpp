#include "PluginProcessMain.h"

#include <chrono>
#include <exception>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "HostProcessExitGuard.h"
#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"
#include "transport/RpcLimits.h"

namespace brpc {
DECLARE_bool(graceful_quit_on_sigterm);
}

namespace dcp::plugin {
int RunPluginProcess(PluginProcessOptions options, PluginCreator creator)
{
    brpc::FLAGS_graceful_quit_on_sigterm = true;
    // brpc 首次查询时才注册信号；装配前安装，启动期间的退出请求也由同一机制保留。
    static_cast<void>(brpc::IsAskedToQuit());
    brpc::FLAGS_max_body_size = kMaxRpcMessageBodyBytes;
    const auto logging = options.logging;
    const auto logFile = options.logFile;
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
            } else {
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
        // 即使装配回滚未排空，也在独立退出保障仍有效时完成停止。
        if (!app.Stop()) {
            HostProcessExitGuard::Fail();
        }
    }
    log::Shutdown();
    return exitCode;
}
}  // namespace dcp::plugin
