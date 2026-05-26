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
#include <iostream>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "PluginHostService.h"
#include "plugin/IPlugin.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginManifest.h"
#include "utils/log.h"

DEFINE_string(library, "", "Path to the plugin shared library (.so)");
DEFINE_string(listen_endpoint, "localhost:0", "brpc listen endpoint");
DEFINE_int32(startup_notify_fd, -1, "FD to report actual listen endpoint");
DEFINE_string(manifest_path, "", "Path to plugin package directory containing plugin.yaml");

namespace {

/**
 * @brief 分配一个空闲的回环端口
 */
int AllocateLoopbackPort() {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    socklen_t len = sizeof(addr);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        close(fd);
        return -1;
    }

    const int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

}  // namespace

int main(int argc, char* argv[]) {
    gflags::SetUsageMessage("DCP Plugin Host - Generic plugin process host");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    if (FLAGS_library.empty()) {
        std::cerr << "[PluginHost] --library is required" << std::endl;
        return 1;
    }

    // 加载 PluginManifest
    dcp::PluginManifest manifest;
    if (!FLAGS_manifest_path.empty()) {
        std::string error;
        if (!dcp::LoadPluginManifest(FLAGS_manifest_path, &manifest, &error)) {
            std::cerr << "[PluginHost] Failed to load manifest from "
                      << FLAGS_manifest_path << ": " << error << std::endl;
            return 1;
        }
    } else {
        std::cerr << "[PluginHost] --manifest_path is required" << std::endl;
        return 1;
    }

    // dlopen 插件 .so
    void* handle = dlopen(FLAGS_library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::cerr << "[PluginHost] dlopen failed: " << dlerror() << std::endl;
        return 1;
    }

    auto createFn = reinterpret_cast<dcp::CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        std::cerr << "[PluginHost] dlsym DCPCreatePlugin failed: " << dlerror() << std::endl;
        dlclose(handle);
        return 1;
    }

    auto destroyFn = reinterpret_cast<dcp::DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        std::cerr << "[PluginHost] dlsym DCPDestroyPlugin failed: " << dlerror() << std::endl;
        dlclose(handle);
        return 1;
    }

    dcp::IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        std::cerr << "[PluginHost] DCPCreatePlugin returned nullptr" << std::endl;
        dlclose(handle);
        return 1;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        std::cerr << "[PluginHost] plugin Initialize failed: rc=" << initRc << std::endl;
        destroyFn(pluginPtr);
        dlclose(handle);
        return 1;
    }

    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 校验 IPlugin 返回的 manifest 与 plugin.yaml 的一致性
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();
    if (runtimeManifest.pluginId != manifest.pluginId) {
        std::cerr << "[PluginHost] plugin_id mismatch: manifest=" << manifest.pluginId
                  << ", runtime=" << runtimeManifest.pluginId << std::endl;
        return 1;
    }

    // 创建 brpc 服务
    brpc::Server server;
    dcp::PluginHostService service(std::move(plugin), manifest);
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        std::cerr << "[PluginHost] Failed to add service" << std::endl;
        return 1;
    }

    // 启动 brpc Server（动态端口时轮询空闲端口）
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    int startRc = -1;
    std::string actualEndpoint = FLAGS_listen_endpoint;
    bool isDynamic = (FLAGS_listen_endpoint == "localhost:0" ||
                      FLAGS_listen_endpoint == "127.0.0.1:0");

    if (isDynamic) {
        for (int i = 0; i < 32; ++i) {
            const int port = AllocateLoopbackPort();
            if (port <= 0) {
                continue;
            }
            actualEndpoint = "127.0.0.1:" + std::to_string(port);
            startRc = server.Start(actualEndpoint.c_str(), &options);
            if (startRc == 0) {
                break;
            }
        }
    } else {
        startRc = server.Start(FLAGS_listen_endpoint.c_str(), &options);
    }

    if (startRc != 0) {
        std::cerr << "[PluginHost] Failed to start server on " << FLAGS_listen_endpoint << std::endl;
        return 1;
    }

    // 通知父进程实际监听地址
    if (FLAGS_startup_notify_fd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(FLAGS_startup_notify_fd, message.data(), message.size()) < 0) {
            std::cerr << "[PluginHost] Failed to report endpoint via fd "
                      << FLAGS_startup_notify_fd << std::endl;
            return 1;
        }
        close(FLAGS_startup_notify_fd);
    }

    LOG(INFO) << "[PluginHost] Plugin " << manifest.pluginId << " v"
              << manifest.pluginVersion << " listening on " << actualEndpoint;

    server.RunUntilAskedToQuit();
    return 0;
}
