/**
 * @file PluginHostMain.cpp
 * @brief 通用插件宿主进程入口
 *
 * 用法：PluginHost --library=<path-to.so> --manifest_path=<package-dir>
 *              [--listen_endpoint=localhost:0] [--startup_notify_fd=<fd>]
 *
 * 流程：
 * 1. 解析 gflags
 * 2. 从 manifest_path 加载 plugin.yaml 获取 PluginManifest
 * 3. dlopen 指定的 .so，通过 DCPCreatePlugin 构造 IPlugin 实例
 * 4. 将 IPlugin 包装为 PluginHostService 注册到 brpc Server
 * 5. 动态端口绑定 → 通知父进程 → 阻塞服务
 */

#include <dlfcn.h>
#include <unistd.h>

#include <cstdlib>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "PluginHostService.h"
#include "plugin/IPlugin.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginMainHelper.h"
#include "plugin/PluginManifest.h"
#include "utils/log.h"

DEFINE_string(library, "", "Path to the plugin shared library (.so)");
// listen_endpoint / startup_notify_fd / manifest_path 已在 PluginMainHelper.cpp 中定义，
// 通过 PluginMainHelper.h 的 DECLARE_* 声明引用

int main(int argc, char* argv[]) {
    gflags::SetUsageMessage("DCP Plugin Host - Generic plugin process host");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    if (FLAGS_library.empty()) {
        ERRLOG("[PluginHost] --library is required");
        return 1;
    }

    // 加载 PluginManifest
    dcp::PluginManifest manifest;
    if (!FLAGS_manifest_path.empty()) {
        std::string error;
        if (!dcp::LoadPluginManifest(FLAGS_manifest_path, &manifest, &error)) {
            ERRLOG("[PluginHost] Failed to load manifest from %s: %s",
                   FLAGS_manifest_path.c_str(), error.c_str());
            return 1;
        }
    } else {
        ERRLOG("[PluginHost] --manifest_path is required");
        return 1;
    }

    // dlopen 插件 .so
    void* handle = dlopen(FLAGS_library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        ERRLOG("[PluginHost] dlopen failed: %s", dlerror());
        return 1;
    }

    auto createFn = reinterpret_cast<dcp::CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        ERRLOG("[PluginHost] dlsym DCPCreatePlugin failed: %s", dlerror());
        dlclose(handle);
        return 1;
    }

    auto destroyFn = reinterpret_cast<dcp::DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        ERRLOG("[PluginHost] dlsym DCPDestroyPlugin failed: %s", dlerror());
        dlclose(handle);
        return 1;
    }

    dcp::IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        ERRLOG("[PluginHost] DCPCreatePlugin returned nullptr");
        dlclose(handle);
        return 1;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        ERRLOG("[PluginHost] plugin Initialize failed: rc=%d", initRc);
        destroyFn(pluginPtr);
        dlclose(handle);
        return 1;
    }

    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 校验 IPlugin 返回的 manifest 与 plugin.yaml 的一致性
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();
    if (runtimeManifest.pluginId != manifest.pluginId) {
        ERRLOG("[PluginHost] plugin_id mismatch: manifest=%s, runtime=%s",
               manifest.pluginId.c_str(), runtimeManifest.pluginId.c_str());
        return 1;
    }

    // 创建 brpc 服务
    brpc::Server server;
    dcp::PluginHostService service(std::move(plugin), manifest);
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("[PluginHost] Failed to add service");
        return 1;
    }

    // 启动 brpc Server（动态端口时轮询空闲端口）
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    std::string actualEndpoint;
    if (!dcp::StartServerWithRetry(&server, FLAGS_listen_endpoint, options, &actualEndpoint)) {
        ERRLOG("[PluginHost] Failed to start server on %s", FLAGS_listen_endpoint.c_str());
        return 1;
    }

    // 通知父进程实际监听地址
    if (FLAGS_startup_notify_fd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(FLAGS_startup_notify_fd, message.data(), message.size()) < 0) {
            ERRLOG("[PluginHost] Failed to report endpoint via fd %d", FLAGS_startup_notify_fd);
            return 1;
        }
        close(FLAGS_startup_notify_fd);
    }

    LOG(INFO) << "[PluginHost] Plugin " << manifest.pluginId << " v"
              << manifest.pluginVersion << " listening on " << actualEndpoint;

    server.RunUntilAskedToQuit();
    return 0;
}
