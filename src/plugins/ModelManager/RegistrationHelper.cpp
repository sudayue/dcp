/**
 * @file RegistrationHelper.cpp
 * @brief Worker 自注册辅助实现
 */

#include "RegistrationHelper.h"

#include <chrono>
#include <thread>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Config/AppConfig.h"
#include "plugins/PluginConstants.h"
#include "Log/Log.h"

namespace dcp {

std::unique_ptr<RegistrationContext> PrepareRegistration(
    const std::string& pluginId,
    const std::string& pluginVersion,
    const std::string& modelInfoJson,
    int catalogId,
    const std::vector<std::string>& algorithms,
    int actualPort,
    const std::string& workerEndpoint)
{
    if (workerEndpoint.empty()) return nullptr;

    auto ctx = std::make_unique<RegistrationContext>();
    ctx->pluginId = pluginId;
    ctx->workerEndpoint = workerEndpoint;

    ctx->regReq.set_plugin_id(pluginId);
    ctx->regReq.set_model_version(pluginVersion);
    ctx->regReq.set_port(actualPort);
    ctx->regReq.set_model_info(modelInfoJson);
    ctx->regReq.set_id(catalogId);
    for (const auto& algo : algorithms) {
        ctx->regReq.add_functions(algo);
    }

    INFOLOG("[RegistrationHelper] Prepared registration: plugin_id=%s worker=%s port=%d",
            pluginId.c_str(), workerEndpoint.c_str(), actualPort);

    return ctx;
}

bool DoRegisterToWorker(const RegistrationContext& ctx)
{
    brpc::Channel regChannel;
    brpc::ChannelOptions regOpts;
    regOpts.protocol = kBrpcProtocol;
    regOpts.connect_timeout_ms = kPluginConnectTimeoutMs;
    regOpts.timeout_ms = kPluginConnectTimeoutMs;
    regOpts.max_retry = 2;

    if (regChannel.Init(ctx.workerEndpoint.c_str(), &regOpts) != 0) {
        return false;
    }

    dcp::worker::v1::ModelRegistryService_Stub stub(&regChannel);
    dcp::worker::v1::RegisterModelResponse regResp;
    brpc::Controller regCntl;

    regCntl.set_timeout_ms(kPluginRegistrationRpcTimeoutMs);
    stub.RegisterModel(&regCntl, &ctx.regReq, &regResp, nullptr);

    return !regCntl.Failed() && regResp.code() == 0;
}

bool TryAutoRegister(const RegistrationContext& ctx)
{
    for (int attempt = 0; attempt < kPluginRegistrationRetryCount; ++attempt) {
        if (DoRegisterToWorker(ctx)) {
            INFOLOG("[RegistrationHelper] Registered with Worker: plugin_id=%s port=%d",
                    ctx.pluginId.c_str(), ctx.regReq.port());
            return true;
        }
    }
    ERRLOG("[RegistrationHelper] Initial registration failed after %d attempts, will retry in background",
           kPluginRegistrationRetryCount);
    return false;
}

void BackgroundRegister(const RegistrationContext& ctx, const std::atomic<bool>& stopFlag)
{
    int backoffMs = 1000;
    constexpr int kMaxBackoffMs = 60000;

    INFOLOG("[RegistrationHelper] Starting background registration retry for plugin_id=%s",
            ctx.pluginId.c_str());

    while (!stopFlag.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));

        if (stopFlag.load(std::memory_order_relaxed)) break;

        if (DoRegisterToWorker(ctx)) {
            INFOLOG("[RegistrationHelper] Background registration succeeded: plugin_id=%s port=%d",
                    ctx.pluginId.c_str(), ctx.regReq.port());
            return;
        }

        backoffMs = std::min(backoffMs * 2, kMaxBackoffMs);
    }
}

}  // namespace dcp
