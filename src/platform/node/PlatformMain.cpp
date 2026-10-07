#include <exception>
#include <iostream>
#include <utility>

#include "App/PlatformApp.h"
#include "Config/YamlReader.h"

int main(int argc, char* argv[])
{
    try {
        auto options = dcp::LoadPlatformOptions(dcp::ParseConfigPath(argc, argv, "config/platform.yaml"));
        dcp::PlatformApp app(std::move(options));
        std::string error;
        if (!app.Start(error)) {
            std::cerr << "Platform 启动失败：" << error << '\n';
            return 1;
        }
        app.RunUntilAskedToQuit();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Platform 配置失败：" << error.what() << '\n';
        return 1;
    }
}
