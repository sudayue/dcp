/**
 * @file ModelManagerMain.cpp
 * @brief ModelManager 进程入口（dcp_model_manager）
 *
 * 直接编译进来的 ModelLoader 加载算法包（model_info.json + 第三方预编译 .so），
 * 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
 *
 * 使用模式：
 *   独立执行：  --model_dir ./my_model/ --input '{"freq":100}'
 *   brpc 服务： --model_dir ./my_model/ --rpc :0 --register_to 127.0.0.1:8721
 *   HTTP 服务： --model_dir ./my_model/ --http :8080
 *   调试：     gdb --args dcp_model_manager --model_dir ./my_model/ --input '...'
 */

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "ModelManagerService.h"
#include "ModelLoader.h"
#include "RegistrationHelper.h"
#include "RegistrationSession.h"
#include "Uuid/Uuid.h"
#include "Log/Log.h"

DEFINE_string(model_dir, "", "Algorithm package directory (containing model_info.json)");
DEFINE_string(rpc, "", "RPC listen endpoint (e.g., 0.0.0.0:8721 or :0 for auto-port)");
DEFINE_string(register_to, "", "Worker endpoint for auto-registration (e.g., 127.0.0.1:8721)");
DEFINE_string(http, "", "HTTP listen endpoint (e.g., 0.0.0.0:8080)");
DEFINE_string(input, "", "Input JSON for one-shot execution (outputs to stdout, then exit)");
DEFINE_string(catalog, "", "Catalog JSON file path for benchmark matching");
DEFINE_string(advertise, "", "Worker 可反连的插件 endpoint；默认使用实际监听地址");
DEFINE_string(registration_secret, "", "插件注册 HMAC 共享密钥");

int main(int argc, char* argv[])
{
    gflags::SetUsageMessage("dcp_model_manager --model_dir <dir> [--rpc <endpoint>] [--input <json>] ...");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 设置日志格式（含源位置、PID、TID）；日志写 stdout，由 dcp-plugins nohup 按实例分文件
    spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%P-%t] [%s:%# %!] %v");

    if (FLAGS_catalog.empty()) {
        ERRLOG("--catalog is required");
        return 1;
    }

    if (FLAGS_model_dir.empty()) {
        ERRLOG("--model_dir is required");
        return 1;
    }

    // 1. 加载模型（解析 model_info.json、算 pluginId、匹配 catalog、dlopen 算法 .so）
    auto loader = dcp::ModelLoader::Load(FLAGS_model_dir, FLAGS_catalog);
    if (!loader) {
        ERRLOG("Load failed for dir=%s, catalog=%s", FLAGS_model_dir.c_str(), FLAGS_catalog.c_str());
        return 1;
    }

    // 在移交所有权给 Service 前拷贝注册/日志所需字段
    const std::string pluginId = loader->GetPluginId();
    const std::string pluginVersion = loader->GetVersion();
    const std::string modelInfoJson = loader->GetModelInfoJson();
    const std::vector<std::string> algorithms = loader->GetAlgorithms();
    const int catalogId = loader->GetCatalogId();

    INFOLOG("Model loaded: pluginId=%s algorithms=%zu catalogId=%d", pluginId.c_str(), algorithms.size(), catalogId);

    // 2. 一次性执行模式
    if (!FLAGS_input.empty()) {
        std::string output;
        int rc = loader->Execute(FLAGS_input, output);
        if (rc != 0) {
            ERRLOG("Execute failed: rc=%d", rc);
            return 1;
        }
        if (!output.empty()) {
            fprintf(stdout, "%s\n", output.c_str());
            fflush(stdout);
        }
        return 0;
    }

    // 3. RPC/HTTP 服务模式
    if (FLAGS_rpc.empty() && FLAGS_http.empty()) {
        INFOLOG("No --rpc, --http, or --input specified. Model loaded successfully.");
        INFOLOG("pluginId=%s algorithms=%zu catalogId=%d", pluginId.c_str(), algorithms.size(), catalogId);
        return 0;
    }

    const std::string instanceId = dcp::GenerateUuidV4();
    const std::string metadataDigest = pluginId;

    // 构建 Service（接管 loader 所有权）
    dcp::ModelManagerService service(std::move(loader), instanceId, metadataDigest);

    brpc::Server server;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Failed to add service");
        return 1;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    std::string listenEndpoint = FLAGS_rpc.empty() ? FLAGS_http : FLAGS_rpc;

    if (server.Start(listenEndpoint.c_str(), &opts) != 0) {
        ERRLOG("Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }
    std::string actualEndpoint = butil::endpoint2str(server.listen_address()).c_str();

    int actualPort = server.listen_address().port;
    INFOLOG("%s v%s listening on %s", pluginId.c_str(), pluginVersion.c_str(), actualEndpoint.c_str());

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 4. 自注册到 Worker
    const std::string advertisedEndpoint = FLAGS_advertise.empty() ? actualEndpoint : FLAGS_advertise;
    auto regCtx = dcp::PrepareRegistration(pluginId, pluginVersion, modelInfoJson, catalogId, algorithms, actualPort,
                                           FLAGS_register_to, instanceId, advertisedEndpoint);

    if (regCtx) {
        dcp::RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(regCtx->regReq);
        sessionOptions.workerEndpoint = regCtx->workerEndpoint;
        sessionOptions.registrationSecret = FLAGS_registration_secret;
        dcp::RegistrationSession registrationSession(std::move(sessionOptions));
        if (!registrationSession.Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: plugin_id=%s", regCtx->pluginId.c_str());
        }
        server.RunUntilAskedToQuit();
        registrationSession.Stop();
    } else {
        if (!FLAGS_register_to.empty()) {
            WARNLOG("Auto-registration skipped (no valid --register_to)");
        }
        INFOLOG("Running standalone (no Worker registration)");
        server.RunUntilAskedToQuit();
    }

    return 0;
}
