/**
 * @file StandaloneMain.cpp
 * @brief 单机模式进程入口
 *
 * @section standalone_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. 命令行 GFlags 参数
 * 2. flagfile 配置文件 (config/standalone.conf)
 * 3. YAML 配置文件 (config/dcp.yaml)
 * 4. 代码默认值
 */

#include <filesystem>
#include <iostream>

#include <gflags/gflags.h>

#include "config/AppConfig.h"
#include "config/ConfigLoader.h"
#include "config/FlagUtils.h"
#include "StandaloneApp.h"

/// 服务端口，默认 8710
DEFINE_int32(port, 8710, "Standalone server port");

/// 插件包目录（构建时 + 运行时加载的插件统一存放）
DEFINE_string(plugin_dir, "./plugins", "Plugin package directory");

/// ZIP 插件包存放目录（解压到 plugin_dir）
DEFINE_string(plugin_zip_dir, "./plugin_zips", "ZIP plugin package directory");

/// 通用 wrapper .so 路径（libdcp_generic_plugin.so）
DEFINE_string(generic_plugin_path, "./lib/libdcp_generic_plugin.so",
              "Path to the generic plugin wrapper .so for runtime-loaded plugins");

/// 日志级别
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/// YAML 配置文件路径
DEFINE_string(config, "config/dcp.yaml", "Path to YAML config file");

int main(int argc, char* argv[]) {
    // 步骤 1：解析 gflags（flagfile + 命令行覆盖）
    google::SetCommandLineOption("flagfile", "config/standalone.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 2：加载 YAML 配置作为默认值
    dcp::AppConfig appConfig;
    if (!FLAGS_config.empty() && std::filesystem::exists(FLAGS_config)) {
        appConfig.LoadFromFile(FLAGS_config);
    }

    // 步骤 3：合并配置（YAML 默认值 → gflags 覆盖）
    dcp::StandaloneApp::Options options;
    options.port = appConfig.standalone.port;
    options.pluginDir = FLAGS_plugin_dir;
    options.pluginZipDir = FLAGS_plugin_zip_dir;
    options.genericPluginPath = FLAGS_generic_plugin_path;
    options.maxCompletedJobs = appConfig.standalone.maxCompletedJobs;
    options.loggingLevel = appConfig.logging.level;
    options.loggingDir = appConfig.logging.dir;

    if (dcp::IsFlagUserSet("port", "8710")) {
        options.port = FLAGS_port;
    }
    if (dcp::IsFlagUserSet("plugin_zip_dir", "./plugin_zips")) {
        options.pluginZipDir = FLAGS_plugin_zip_dir;
    }
    if (dcp::IsFlagUserSet("logging_level", "INFO")) {
        options.loggingLevel = FLAGS_logging_level;
    }
    if (dcp::IsFlagUserSet("logging_dir", "./logs")) {
        options.loggingDir = FLAGS_logging_dir;
    }

    // 步骤 4：启动应用
    dcp::StandaloneApp app(options);
    if (!app.Start()) {
        std::cerr << "[DCP] Standalone failed to start" << std::endl;
        return 1;
    }

    app.RunUntilAskedToQuit();
    app.Stop();
    std::cout << "[DCP] Standalone exited" << std::endl;
    return 0;
}
