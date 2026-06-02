/**
 * @file PluginHostMain.cpp
 * @brief 通用插件宿主进程入口
 *
 * 用法：PluginHost <listen_endpoint> <startup_notify_fd> <manifest_path> <library>
 *
 * 位置参数（由 PluginProcessLauncher 传入）：
 *   argv[1] = listen_endpoint  监听地址（如 localhost:0 表示动态端口）
 *   argv[2] = startup_notify_fd 启动通知管道写端 fd（-1 表示不需要通知）
 *   argv[3] = manifest_path    plugin.yaml 所在目录
 *   argv[4] = library          插件 .so 路径
 *
 * 流程：
 * 1. 解析位置参数
 * 2. 从 manifest_path 加载 plugin.yaml 获取 PluginManifest
 * 3. dlopen 指定的 .so，通过 DCPCreatePlugin 构造 IPlugin 实例
 * 4. 将 IPlugin 包装为 PluginHostService 注册到 brpc Server
 * 5. 动态端口绑定 → 通知父进程 → 阻塞服务
 */

#include <dlfcn.h>
#include <unistd.h>

#include <cstdlib>
#include <string>

#include <brpc/server.h>

#include "PluginHostService.h"
#include "plugin/IPlugin.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginMainHelper.h"
#include "plugin/PluginManifest.h"
#include "utils/log.h"

int main(int argc, char* argv[]) {
    // argv[0] = executable path
    // argv[1] = listen_endpoint
    // argv[2] = startup_notify_fd
    // argv[3] = manifest_path
    // argv[4] = library
    if (argc < 5) {
        ERRLOG("[PluginHost] Usage: %s <listen_endpoint> <startup_notify_fd>"
               " <manifest_path> <library>",
               argc > 0 ? argv[0] : "dcp_PluginHost");
        return 1;
    }

    std::string listenEndpoint = argv[1];
    int startupNotifyFd = std::stoi(argv[2]);
    std::string manifestPath = argv[3];
    std::string library = argv[4];

    if (library.empty()) {
        ERRLOG("[PluginHost] library is required");
        return 1;
    }

    // 加载 PluginManifest
    dcp::PluginManifest manifest;
    if (!manifestPath.empty()) {
        std::string error;
        if (!dcp::LoadPluginManifest(manifestPath, &manifest, &error)) {
            ERRLOG("[PluginHost] Failed to load manifest from %s: %s",
                   manifestPath.c_str(), error.c_str());
            return 1;
        }
    } else {
        ERRLOG("[PluginHost] manifest_path is required");
        return 1;
    }

    // dlopen 插件 .so
    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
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
    if (!dcp::StartServerWithRetry(&server, listenEndpoint, options, &actualEndpoint)) {
        ERRLOG("[PluginHost] Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }

    // 通知父进程实际监听地址
    if (startupNotifyFd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(startupNotifyFd, message.data(), message.size()) < 0) {
            ERRLOG("[PluginHost] Failed to report endpoint via fd %d", startupNotifyFd);
            return 1;
        }
        close(startupNotifyFd);
    }

    LOG(INFO) << "[PluginHost] Plugin " << manifest.pluginId << " v"
              << manifest.pluginVersion << " listening on " << actualEndpoint;

    server.RunUntilAskedToQuit();
    return 0;
}
