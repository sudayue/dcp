/**
 * @file HostMainHelper.cpp
 * @brief 模型管理插件进程入口辅助实现
 */

#include "HostMainHelper.h"

#include "net/PortUtils.h"

namespace dcp {

bool IsDynamicEndpoint(const std::string& endpoint)
{
    return endpoint == "localhost:0" || endpoint == "127.0.0.1:0";
}

bool StartServerWithRetry(const StartServerOptions& opts, std::string* outEndpoint)
{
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

}  // namespace dcp
