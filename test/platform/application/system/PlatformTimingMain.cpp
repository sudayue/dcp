/** @brief 使用正式 PlatformApp 的秒级期限测试宿主；固定测试策略不暴露给生产配置。 */
#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <utility>

#include <brpc/controller.h>
#include <gflags/gflags.h>

#include "application/PlatformApp.h"
#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"

namespace brpc {
DECLARE_bool(graceful_quit_on_sigterm);
}

int main(int argc, char* argv[])
{
    try {
        brpc::FLAGS_graceful_quit_on_sigterm = true;
        static_cast<void>(brpc::IsAskedToQuit());
        const auto path = dcp::ParseConfigPath(argc, argv, "conf/platform.yaml");
        auto options = dcp::LoadPlatformOptions(path);
        options.invocationTimeout = std::chrono::milliseconds(3000);
        options.jobs.tombstoneRetention = std::chrono::seconds(10);
        options.dispatch.sweepInterval = std::chrono::milliseconds(20);
        dcp::log::Init(dcp::log::LoadLogConfig(dcp::YamlReader(path)), options.logFile);
        dcp::PlatformApp app(std::move(options));
        std::string error;
        if (!app.Start(error)) {
            std::cerr << "Platform 测试宿主启动失败：" << error << '\n';
            return 1;
        }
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
