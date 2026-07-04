/**
 * @file PluginMainHelper.cpp
 * @brief 插件握手协议实现
 */

#include "PluginMainHelper.h"

#include <brpc/controller.h>
#include "plugin_runtime.pb.h"

namespace dcp {

bool DoHandshakeRpc(dcp::plugin::v1::PluginRuntimeService_Stub& stub,
                    int expectedProtocolVersion,
                    int timeoutMs)
{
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
