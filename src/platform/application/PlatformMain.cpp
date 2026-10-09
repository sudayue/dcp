#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <utility>

#include <brpc/controller.h>

#include "PlatformApp.h"
#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"

int main(int argc, char* argv[])
{
    try {
        const auto path = dcp::ParseConfigPath(argc, argv, "config/platform.yaml");
        auto options = dcp::LoadPlatformOptions(path);
        dcp::log::Init(dcp::log::LoadLogConfig(dcp::YamlReader(path)), "./logs/platform.log");
        dcp::PlatformApp app(std::move(options));
        std::string error;
        if (!app.Start(error)) {
            std::cerr << "Platform 启动失败：" << error << '\n';
            return 1;
        }
        std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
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
