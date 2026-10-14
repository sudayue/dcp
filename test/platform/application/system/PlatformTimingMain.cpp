/** @brief 使用正式 PlatformApp 的秒级期限测试宿主；固定测试策略不暴露给生产配置。 */
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <utility>

#include <brpc/controller.h>

#include "application/PlatformApp.h"
#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"

int main(int argc, char* argv[])
{
    try {
        const auto path = dcp::ParseConfigPath(argc, argv, "config/platform.yaml");
        auto options = dcp::LoadPlatformOptions(path);
        options.invocationTimeout = std::chrono::milliseconds(3000);
        options.jobs.resultRetention = std::chrono::milliseconds(1500);
        options.jobs.tombstoneRetention = std::chrono::seconds(10);
        options.dispatch.sweepInterval = std::chrono::milliseconds(20);
        dcp::log::Init(dcp::log::LoadLogConfig(dcp::YamlReader(path)), options.logFile);
        dcp::PlatformApp app(std::move(options));
        std::string error;
        if (!app.Start(error)) {
            std::cerr << "Platform 测试宿主启动失败：" << error << '\n';
            return 1;
        }
        std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
        if (!app.RunUntilAskedToQuit()) {
            std::cerr << "Platform 测试宿主停止期限内未排空\n";
            std::_Exit(2);
        }
        dcp::log::Shutdown();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Platform 测试宿主配置失败：" << error.what() << '\n';
        return 1;
    }
}
