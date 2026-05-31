/**
 * @file PluginMainHelper.h
 * @brief 插件进程入口辅助
 *
 * 提供 RunPluginMain<ServiceT>() 模板函数封装插件进程的完整启动流程：
 * gflags 解析 → PluginManifest 加载 → ServiceT 构造 → brpc 注册 →
 * 动态端口绑定 → 通知父进程 → 阻塞服务。
 *
 * ServiceT 须继承 PluginRuntimeService 且可从 const PluginManifest& 构造。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H
#define DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H

#include <unistd.h>

#include <string_view>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "PluginManifest.h"
#include "utils/log.h"

DECLARE_string(listen_endpoint);
DECLARE_int32(startup_notify_fd);
DECLARE_string(manifest_path);

namespace dcp {

/**
 * @brief 分配一个空闲的回环端口
 *
 * 创建临时 socket 绑定端口 0 取得系统分配的端口号后立即释放。
 *
 * @return 端口号，失败返回 -1
 */
int AllocateLoopbackPort();

/**
 * @brief 判断是否为动态端口标记（localhost:0 / 127.0.0.1:0）
 */
bool IsDynamicEndpoint(std::string_view endpoint);

/**
 * @brief 启动 brpc Server，动态端口时最多重试 maxRetries 次
 *
 * @param server brpc Server 实例
 * @param listenEndpoint 监听地址（如 localhost:0 表示动态端口）
 * @param options ServerOptions
 * @param outEndpoint [out] 实际监听地址
 * @param maxRetries 动态端口时的最大重试次数
 * @return true 启动成功，false 所有重试均失败
 */
inline bool StartServerWithRetry(brpc::Server* server,
                                  const std::string& listenEndpoint,
                                  const brpc::ServerOptions& options,
                                  std::string* outEndpoint,
                                  int maxRetries = 32) {
    if (IsDynamicEndpoint(listenEndpoint)) {
        for (int i = 0; i < maxRetries; ++i) {
            const int port = AllocateLoopbackPort();
            if (port <= 0) {
                continue;
            }
            *outEndpoint = "127.0.0.1:" + std::to_string(port);
            if (server->Start(outEndpoint->c_str(), &options) == 0) {
                return true;
            }
        }
        return false;
    }
    *outEndpoint = listenEndpoint;
    return server->Start(listenEndpoint.c_str(), &options) == 0;
}

/**
 * @brief 标准插件进程入口
 *
 * @tparam ServiceT 插件服务类型，须继承 PluginRuntimeService 且可从 const PluginManifest& 构造
 *
 * 流程：
 * 1. 解析 gflags（listen_endpoint、startup_notify_fd、manifest_path）
 * 2. 从 manifest_path/plugin.yaml 加载 PluginManifest
 * 3. 用 manifest 构造 ServiceT 实例
 * 4. 注册到 brpc::Server
 * 5. 启动服务（动态端口时最多重试 32 次）
 * 6. 通过 startup_notify_fd 向父进程报告实际监听地址
 * 7. 阻塞运行直到收到退出信号
 *
 * @param argc main 入参
 * @param argv main 入参
 * @return 0 成功，1 失败
 */
template <typename ServiceT>
int RunPluginMain(int argc, char* argv[]) {
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 加载 manifest
    PluginManifest manifest;
    if (!FLAGS_manifest_path.empty()) {
        std::string error;
        if (!LoadPluginManifest(FLAGS_manifest_path, &manifest, &error)) {
            LOG(ERROR) << "[DCP] Failed to load plugin manifest from "
                       << FLAGS_manifest_path << ": " << error;
            return 1;
        }
    }

    if (manifest.pluginId.empty() || manifest.pluginVersion.empty() ||
        manifest.algorithms.empty()) {
        LOG(ERROR) << "[DCP] Incomplete plugin manifest: plugin_id="
                   << manifest.pluginId << " plugin_version="
                   << manifest.pluginVersion
                   << " algorithms=" << manifest.algorithms.size();
        return 1;
    }

    // 创建服务与 brpc Server
    brpc::Server server;
    ServiceT service(manifest);
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        LOG(ERROR) << "[DCP] Failed to add plugin service to brpc server";
        return 1;
    }

    // 启动服务（动态端口时轮询空闲端口）
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    int startRc = -1;
    std::string actualEndpoint;
    if (!StartServerWithRetry(&server, FLAGS_listen_endpoint, options, &actualEndpoint)) {
        LOG(ERROR) << "[DCP] Failed to start plugin server on "
                   << FLAGS_listen_endpoint;
        return 1;
    }

    // 通知父进程实际监听地址
    if (FLAGS_startup_notify_fd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint =
            "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(FLAGS_startup_notify_fd, message.data(), message.size()) < 0) {
            LOG(ERROR) << "[DCP] Failed to report plugin endpoint via fd "
                       << FLAGS_startup_notify_fd;
            return 1;
        }
        close(FLAGS_startup_notify_fd);
    }

    LOG(INFO) << "[DCP] Plugin " << manifest.pluginId << " v"
              << manifest.pluginVersion << " listening on " << actualEndpoint;

    server.RunUntilAskedToQuit();
    return 0;
}

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H
