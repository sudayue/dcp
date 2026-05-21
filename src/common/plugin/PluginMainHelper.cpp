/**
 * @file PluginMainHelper.cpp
 * @brief 插件进程入口辅助实现
 */

#include "PluginMainHelper.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

DEFINE_string(listen_endpoint, "localhost:0",
              "Plugin service listen endpoint");
DEFINE_int32(startup_notify_fd, -1,
             "FD used to report the actual listen endpoint");
DEFINE_string(manifest_path, "",
              "Path to plugin package directory containing plugin.yaml");

namespace dcp {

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

}  // namespace dcp
