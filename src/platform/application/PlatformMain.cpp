#include <cstdlib>
#include <exception>
#include <iostream>
#include <utility>

#include <brpc/controller.h>
#include <gflags/gflags.h>

#include "PlatformApp.h"
#include "PlatformConfigCommand.h"
#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"
#include "infra/memory/MemoryBudget.h"

namespace brpc {
DECLARE_bool(graceful_quit_on_sigterm);
}

int main(int argc, char* argv[])
{
    try {
        brpc::FLAGS_graceful_quit_on_sigterm = true;
        // 在配置读取和启动前安装 brpc 原生退出处理器，覆盖启动期间收到的 SIGTERM。
        static_cast<void>(brpc::IsAskedToQuit());
        const auto command = dcp::ParsePlatformConfigCommand(argc, argv);
        if (dcp::RunPlatformConfigCommand(command, std::cout)) {
            return 0;
        }
        const auto& path = command.configPath;
        const dcp::YamlReader reader(path);
        auto options = dcp::LoadPlatformOptions(reader);
        dcp::memory::VerifyProcessMemoryBoundary(options.memoryMaxBytes);
        const auto logging = dcp::log::LoadLogConfig(reader);
        const auto logFile = options.logFile;
        dcp::PlatformApp app(std::move(options));
        dcp::log::Init(logging, logFile);
        std::string error;
        if (!app.Start(error)) {
            std::cerr << "Platform 启动失败：" << error << '\n';
            return 1;
        }
        if (!app.RunUntilAskedToQuit()) {
            std::cerr << "Platform停止期限内仍未实际排空，进程以失败状态退出\n";
            std::_Exit(2);
        }
        dcp::log::Shutdown();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Platform 配置失败：" << error.what() << '\n';
        return 1;
    }
}
