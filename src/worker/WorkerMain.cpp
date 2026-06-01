/**
 * @file WorkerMain.cpp
 * @brief Worker 进程入口
 *
 * @section worker_main_config 配置优先级
 *
 * 配置加载优先级（从高到低）：
 * 1. 命令行 GFlags 参数
 * 2. flagfile 配置文件 (config/worker.conf)
 * 3. YAML 配置文件 (config/dcp.yaml)
 * 4. 代码默认值
 */

#include <filesystem>
#include <gflags/gflags.h>

#include "config/AppConfig.h"
#include "config/ConfigLoader.h"
#include "config/FlagUtils.h"
#include "utils/log.h"
#include "WorkerApp.h"

/// Master 地址
DEFINE_string(master_endpoint, "127.0.0.1:8710", "Master address");

/// Worker 监听地址
DEFINE_string(worker_endpoint, "127.0.0.1:8720", "Worker listen endpoint");

/// 日志级别
DEFINE_string(logging_level, "INFO", "Log level: INFO, WARNING, ERROR, FATAL");

/// 日志输出目录
DEFINE_string(logging_dir, "./logs", "Log directory");

/// 算法插件包根目录
DEFINE_string(plugin_dir, "./plugins", "Plugin package root directory");

/// ZIP 插件包存放目录（解压到 plugin_dir）
DEFINE_string(plugin_zip_dir, "./plugin_zips", "ZIP plugin package directory");

/// PluginHost 可执行文件路径（library 模式插件需要）
DEFINE_string(plugin_host_path, "", "Path to dcp_PluginHost binary (required for library-mode plugins)");

/// 通用 wrapper .so 路径（ZIP 解压后 plugin.yaml 的 library 字段）
DEFINE_string(generic_plugin_so, "./lib/libdcp_generic_plugin.so",
              "Path to generic wrapper .so (for ZIP plugin extraction)");

/// YAML 配置文件路径
DEFINE_string(config, "config/dcp.yaml", "Path to YAML config file");

int main(int argc, char* argv[]) {
    // 步骤 1：解析 gflags（获取 --config 路径和覆盖参数）
    google::SetCommandLineOption("flagfile", "config/worker.conf");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 步骤 2：加载 YAML 配置文件
    dcp::AppConfig appConfig;
    if (!FLAGS_config.empty() && std::filesystem::exists(FLAGS_config)) {
        appConfig.LoadFromFile(FLAGS_config);
    }

    // 步骤 3：构建 Options，YAML 提供默认值，gflags 覆盖
    dcp::WorkerApp::Options options;
    options.masterAddress = appConfig.worker.masterAddress;
    options.workerEndpoint = appConfig.worker.endpoint;
    options.pluginDir = appConfig.worker.pluginDir;
    options.pluginZipDir = appConfig.worker.pluginZipDir;
    options.pluginHostPath = appConfig.worker.pluginHostPath;
    options.genericPluginPath = appConfig.worker.genericPluginPath;

    // gflags 覆盖（命令行 > flagfile > YAML）
    if (dcp::IsFlagUserSet("master_endpoint", "127.0.0.1:8710")) {
        options.masterAddress = FLAGS_master_endpoint;
    }
    if (dcp::IsFlagUserSet("worker_endpoint", "127.0.0.1:8720")) {
        options.workerEndpoint = FLAGS_worker_endpoint;
    }
    if (dcp::IsFlagUserSet("plugin_dir", "./plugins")) {
        options.pluginDir = FLAGS_plugin_dir;
    }
    if (dcp::IsFlagUserSet("plugin_zip_dir", "./plugin_zips")) {
        options.pluginZipDir = FLAGS_plugin_zip_dir;
    }
    if (dcp::IsFlagUserSet("plugin_host_path", "")) {
        options.pluginHostPath = FLAGS_plugin_host_path;
    }
    if (dcp::IsFlagUserSet("generic_plugin_so", "./lib/libdcp_generic_plugin.so")) {
        options.genericPluginPath = FLAGS_generic_plugin_so;
    }

    // 步骤 4：创建并启动 WorkerApp
    dcp::WorkerApp app(options);
    if (!app.Start()) {
        ERRLOG("[DCP] worker start failed. master=%s, endpoint=%s",
               options.masterAddress.c_str(), options.workerEndpoint.c_str());
        return 1;
    }
    INFOLOG("[DCP] worker started. master=%s, endpoint=%s",
            options.masterAddress.c_str(), options.workerEndpoint.c_str());

    app.RunUntilAskedToQuit();
    app.Stop();
    INFOLOG("[DCP] worker stopped.");
    return 0;
}
