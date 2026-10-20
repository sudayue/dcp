#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <utility>

#include <brpc/controller.h>

#include "PlatformApp.h"
#include "PlatformConfigCommand.h"
#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"
#include "infra/process/StartupReadiness.h"

int main(int argc, char* argv[])
{
    try {
        std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
        const auto command = dcp::ParsePlatformConfigCommand(argc, argv);
        if (dcp::RunPlatformConfigCommand(command, std::cout)) {
            return 0;
        }
        dcp::process::StartupReadiness readiness;
        const auto& path = command.configPath;
        const dcp::YamlReader reader(path);
        auto options = dcp::LoadPlatformOptions(reader);
        const auto logging = dcp::log::LoadLogConfig(reader);
        const auto logFile = options.logFile;
        dcp::PlatformApp app(std::move(options));
        dcp::log::Init(logging, logFile);
        std::string error;
        if (!app.Start(error)) {
            std::cerr << "Platform 启动失败：" << error << '\n';
            return 1;
        }
        if (!brpc::IsAskedToQuit()) {
            readiness.Notify();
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
