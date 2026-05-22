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
#include "StandaloneApp.h"

/// 服务端口，默认 8710
DEFINE_int32(port, 8710, "Standalone server port");

/// 结果输出目录
DEFINE_string(output_dir, "./outputs", "Output directory");

/// 插件包目录（含 plugin.yaml 和 .so 的包根）
DEFINE_string(plugin_dir, "./plugins", "Plugin package directory");

/// 日志级别
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/// YAML 配置文件路径
DEFINE_string(config, "config/dcp.yaml", "Path to YAML config file");

int main(int argc, char* argv[]) {
    // 步骤 1：解析 gflags（获取 --config 路径和覆盖参数）
    google::SetCommandLineOption("flagfile", "config/standalone.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 2：加载 YAML 配置文件
    dcp::AppConfig appConfig;
    if (!FLAGS_config.empty() && std::filesystem::exists(FLAGS_config)) {
        appConfig.LoadFromFile(FLAGS_config);
    }

    // 步骤 3：构建 Options，YAML 提供默认值，gflags 覆盖
    dcp::StandaloneApp::Options options;
    options.port = appConfig.standalone.port;
    options.outputDir = appConfig.standalone.outputDir;
    options.pluginDir = FLAGS_plugin_dir;
    options.loggingLevel = FLAGS_logging_level;
    options.loggingDir = FLAGS_logging_dir;

    // gflags 覆盖（命令行 > flagfile > YAML）
    {
        google::CommandLineFlagInfo info = google::GetCommandLineFlagInfoOrDie("port");
        if (!info.is_default || info.default_value != "8710") {
            options.port = FLAGS_port;
        }
    }
    {
        google::CommandLineFlagInfo info = google::GetCommandLineFlagInfoOrDie("output_dir");
        if (!info.is_default || info.default_value != "./outputs") {
            options.outputDir = FLAGS_output_dir;
        }
    }

    // 步骤 4：创建并启动应用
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
