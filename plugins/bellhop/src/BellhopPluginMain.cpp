/**
 * @file BellhopPluginMain.cpp
 * @brief Bellhop 插件进程入口
 *
 * PluginProcessLauncher 以固定参数拉起本进程：--listen_endpoint=localhost:0、
 * --startup_notify_fd=<管道写端>。动态端口时先选空闲回环端口再 Start；随后将
 * 「127.0.0.1:<port>\n」写入 startup_notify_fd，父进程读该行作为 brpc endpoint。
 */

#include <iostream>
#include <string_view>
#include <string>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "BellhopPluginService.h"

DEFINE_string(listen_endpoint, "localhost:0", "Plugin service listen endpoint");
DEFINE_int32(startup_notify_fd, -1, "FD used to report the actual listen endpoint");

namespace {

/** 绑定随机回环端口后仅用于解析端口号，再释放；与 brpc 实际监听端口一致策略。 */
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

bool IsDynamicEndpoint(std::string_view endpoint) {
    return endpoint == "localhost:0" || endpoint == "127.0.0.1:0";
}

}  // namespace

int main(int argc, char* argv[]) {
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    brpc::Server server;
    dcp::BellhopPluginServiceImpl service;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        std::cerr << "[DCP] failed to add bellhop plugin service" << std::endl;
        return 1;
    }

    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    int startRc = -1;
    std::string actualEndpoint = FLAGS_listen_endpoint;
    if (IsDynamicEndpoint(FLAGS_listen_endpoint)) {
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
        std::cerr << "[DCP] failed to start bellhop plugin server on "
                  << FLAGS_listen_endpoint << std::endl;
        return 1;
    }

    if (FLAGS_startup_notify_fd >= 0) {
        const auto listenAddress = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(listenAddress.port);
        const std::string message = endpoint + "\n";
        if (write(FLAGS_startup_notify_fd, message.data(), message.size()) < 0) {
            std::cerr << "[DCP] failed to report bellhop plugin endpoint" << std::endl;
            return 1;
        }
        close(FLAGS_startup_notify_fd);
    }

    server.RunUntilAskedToQuit();
    return 0;
}
