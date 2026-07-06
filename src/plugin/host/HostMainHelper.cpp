/**
 * @file HostMainHelper.cpp
 * @brief 插件宿主进程入口辅助实现
 */

#include "HostMainHelper.h"

namespace dcp {

bool StartServer(const StartServerOptions& opts, std::string* outEndpoint)
{
    // 绑定到 listenEndpoint（端口 0 时由内核原子分配），固定/动态端口统一此路径。
    // 无预分配端口、无 TOCTOU 竞争、无重试。
    if (opts.server->Start(opts.listenEndpoint.c_str(), &opts.options) != 0) {
        return false;
    }

    *outEndpoint = butil::endpoint2str(opts.server->listen_address()).c_str();
    return true;
}

}  // namespace dcp
