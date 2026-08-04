/**
 * @file PluginHostMain.cpp
 * @brief 框架插件宿主进程入口（dcp_plugin_host）
 *
 * 薄入口：解析参数、加载共享配置、应用显式覆盖、初始化日志并驱动 App 生命周期。
 */

#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <brpc/server.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "plugins/Core/PluginProcessConfig.h"
#include "plugins/Host/App/PluginHostApp.h"
#include "plugins/Host/Executor/HostExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"

namespace fs = std::filesystem;

namespace {

bool StartsWithOption(const char* argument)
{
    return argument != nullptr && std::string_view(argument).rfind("--", 0) == 0;
}

std::string ReadOption(int argc, char* argv[], int firstOption, std::string_view prefix)
{
    for (int index = firstOption; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument.rfind(prefix, 0) == 0) {
            return argument.substr(prefix.size());
        }
    }
    return "";
}

bool HasOption(int argc, char* argv[], int firstOption, std::string_view option)
{
    for (int index = firstOption; index < argc; ++index) {
        if (std::string_view(argv[index]) == option) {
            return true;
        }
    }
    return false;
}

bool IsKnownOption(std::string_view argument)
{
    return argument == "--verify" || argument == "--help" ||
           argument.rfind("--config=", 0) == 0 ||
           argument.rfind("--plugin_db=", 0) == 0 ||
           argument.rfind("--advertise=", 0) == 0 ||
           argument.rfind("--worker_endpoint=", 0) == 0;
}

bool ValidateOptions(int argc, char* argv[], int firstOption)
{
    for (int index = firstOption; index < argc; ++index) {
        if (!IsKnownOption(argv[index])) {
            ERRLOG("未知参数: %s", argv[index]);
            return false;
        }
    }
    return true;
}

void PrintUsage(const char* program)
{
    ERRLOG(
        "用法:\n"
        "  %s --config=<instance.yaml> [--verify]\n"
        "  %s <listen_endpoint> <startup_notify_fd> <plugin_dir> [legacy_library] "
        "--plugin_db=<path> [--config=<path>] [--advertise=<endpoint>] "
        "[--worker_endpoint=<endpoint>] [--verify]",
        program, program);
}

bool ParseStartupNotifyFd(std::string_view argument, int& startupNotifyFd)
{
    const auto parsed = std::from_chars(argument.data(), argument.data() + argument.size(), startupNotifyFd);
    return parsed.ec == std::errc{} && parsed.ptr == argument.data() + argument.size() && startupNotifyFd >= -1;
}

int RunVerify(const dcp::PluginProcessConfig& processConfig)
{
    if (processConfig.packageDir.empty() || processConfig.pluginDbPath.empty()) {
        fprintf(stdout, "verify=FAILED\n");
        fprintf(stdout, "error=Host 校验模式必须配置 plugin.package_dir 与 plugin.db_path\n");
        fflush(stdout);
        return 1;
    }

    dcp::plugin::PluginIdentityResolver resolver(processConfig.pluginDbPath);
    std::string error;
    auto executor = dcp::plugin::HostExecutor::Load(processConfig.packageDir, &resolver, error);
    if (executor == nullptr) {
        fprintf(stdout, "plugin_dir=%s\n", processConfig.packageDir.c_str());
        fprintf(stdout, "verify=FAILED\n");
        fprintf(stdout, "error=%s\n", error.c_str());
        fflush(stdout);
        return 1;
    }

    const std::int64_t pluginId = executor->Descriptor().identity.pluginId;
    fprintf(stdout, "plugin_dir=%s\n", processConfig.packageDir.c_str());
    fprintf(stdout, "plugin_id=%lld\n", static_cast<long long>(pluginId));
    fprintf(stdout, "route_key=host/%lld\n", static_cast<long long>(pluginId));
    fflush(stdout);
    return 0;
}

}  // namespace

int main(int argc, char* argv[])
{
    const char* program = argc > 0 ? argv[0] : "dcp_plugin_host";
    const bool firstArgumentIsOption = argc >= 2 && StartsWithOption(argv[1]);
    const bool legacyMode = argc >= 4 && !firstArgumentIsOption;
    if (argc < 2 || (!firstArgumentIsOption && !legacyMode)) {
        PrintUsage(program);
        return 1;
    }

    // 旧位置参数只作为一个发布周期的兼容入口；新部署统一传实例 YAML。
    const int firstOption = legacyMode
                                ? (argc > 4 && !StartsWithOption(argv[4]) ? 5 : 4)
                                : 1;
    if (HasOption(argc, argv, firstOption, "--help")) {
        PrintUsage(program);
        return 0;
    }
    if (!ValidateOptions(argc, argv, firstOption)) {
        return 1;
    }

    dcp::PluginProcessConfig processConfig;
    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");
    if (!fs::exists(configPath) && configPath == "config/dcp.yaml" && fs::exists("/opt/dcp/conf/dcp.yaml")) {
        configPath = "/opt/dcp/conf/dcp.yaml";
    }

    if (fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadPluginProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("PluginHost 配置加载失败: %s", error.what());
            return 1;
        }
    } else if (!legacyMode) {
        ERRLOG("PluginHost 实例配置不存在: %s", configPath.c_str());
        return 1;
    }

    int startupNotifyFd = -1;
    if (legacyMode) {
        processConfig.listenEndpoint = argv[1];
        processConfig.packageDir = argv[3];
        if (!ParseStartupNotifyFd(argv[2], startupNotifyFd)) {
            ERRLOG("startup_notify_fd 无效: %s", argv[2]);
            return 1;
        }
    }

    // CLI 只覆盖明确提供的兼容字段；config-only 模式完全由实例 YAML 驱动。
    const std::string pluginDbPath = ReadOption(argc, argv, firstOption, "--plugin_db=");
    if (!pluginDbPath.empty()) {
        processConfig.pluginDbPath = pluginDbPath;
    }
    const std::string advertiseEndpoint = ReadOption(argc, argv, firstOption, "--advertise=");
    if (!advertiseEndpoint.empty()) {
        processConfig.advertiseEndpoint = advertiseEndpoint;
    } else if (legacyMode && processConfig.advertiseEndpoint.empty()) {
        processConfig.advertiseEndpoint = processConfig.listenEndpoint;
    }
    const std::string workerEndpoint = ReadOption(argc, argv, firstOption, "--worker_endpoint=");
    if (!workerEndpoint.empty()) {
        processConfig.workerEndpoint = workerEndpoint;
    }

    if (processConfig.pluginDbPath.empty()) {
        ERRLOG("必须通过 --plugin_db=<path> 或 plugin.db_path 提供插件权威数据库");
        return 1;
    }

    dcp::log::Init(processConfig.logging, "./logs/plugin_host.log");

    if (HasOption(argc, argv, firstOption, "--verify")) {
        const int result = RunVerify(processConfig);
        dcp::log::Shutdown();
        return result;
    }

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    dcp::PluginHostAppOptions appOptions;
    appOptions.process = std::move(processConfig);
    appOptions.startupNotifyFd = startupNotifyFd;
    dcp::PluginHostApp app(std::move(appOptions));
    if (!app.Start()) {
        ERRLOG("PluginHost 启动失败");
        dcp::log::Shutdown();
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    dcp::log::Shutdown();
    return 0;
}
