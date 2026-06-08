/**
 * @file PluginMainHelper.cpp
 * @brief 插件进程入口辅助实现
 */

#include "PluginMainHelper.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <brpc/controller.h>
#include "plugin_runtime.pb.h"

namespace dcp {

/// 分配一个可用的回环端口（bind port 0 后读取实际端口号）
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

bool IsDynamicEndpoint(const std::string& endpoint) {
    return endpoint == "localhost:0" || endpoint == "127.0.0.1:0";
}

bool StartServerWithRetry(const StartServerOptions& opts, std::string* outEndpoint) {
    if (IsDynamicEndpoint(opts.listenEndpoint)) {
        for (int i = 0; i < opts.maxRetries; ++i) {
            const int port = AllocateLoopbackPort();
            if (port <= 0) {
                continue;
            }
            *outEndpoint = "127.0.0.1:" + std::to_string(port);
            if (opts.server->Start(outEndpoint->c_str(), &opts.options) == 0) {
                return true;
            }
        }
        return false;
    }
    *outEndpoint = opts.listenEndpoint;
    return opts.server->Start(opts.listenEndpoint.c_str(), &opts.options) == 0;
}

bool DoHandshakeRpc(dcp::plugin::v1::PluginRuntimeService_Stub& stub,
                    int expectedProtocolVersion,
                    int timeoutMs) {
    dcp::plugin::v1::PluginHandshakeRequest req;
    req.set_protocol_version(expectedProtocolVersion);

    dcp::plugin::v1::PluginHandshakeResponse resp;
    brpc::Controller cntl;
    cntl.set_timeout_ms(timeoutMs);

    stub.Handshake(&cntl, &req, &resp, nullptr);

    if (cntl.Failed()) {
        return false;
    }
    if (resp.code() != 0) {
        return false;
    }
    if (resp.protocol_version() != expectedProtocolVersion) {
        return false;
    }
    return true;
}

}  // namespace dcp
