/**
 * @file ModelManagerMain.cpp
 * @brief ModelManager 进程入口（dcp_model_manager）
 *
 * dlopen + dlsym 加载 libdcp_model_loader.so 的 C ABI 函数，
 * 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
 *
 * 使用模式：
 *   独立执行：  --model_dir ./my_model/ --input '{"freq":100}'
 *   brpc 服务： --model_dir ./my_model/ --rpc :0 --register_to 127.0.0.1:8721
 *   HTTP 服务： --model_dir ./my_model/ --http :8080
 *   调试：     gdb --args dcp_model_manager --model_dir ./my_model/ --input '...'
 */

#include <dlfcn.h>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "ModelManagerService.h"
#include "RegistrationHelper.h"
#include "plugins/PluginConstants.h"
#include "Log/Log.h"

DEFINE_string(model_dir, "", "Algorithm package directory (containing model_info.json)");
DEFINE_string(rpc, "", "RPC listen endpoint (e.g., 0.0.0.0:8721 or :0 for auto-port)");
DEFINE_string(register_to, "", "Worker endpoint for auto-registration (e.g., 127.0.0.1:8721)");
DEFINE_string(http, "", "HTTP listen endpoint (e.g., 0.0.0.0:8080)");
DEFINE_string(input, "", "Input JSON for one-shot execution (outputs to stdout, then exit)");
DEFINE_string(catalog, "", "Catalog JSON file path for benchmark matching");

namespace {

struct LoaderFunctions {
    void* soHandle = nullptr;
    ModelLoaderInitFn initFn = nullptr;
    ModelLoaderExecuteFn executeFn = nullptr;
    ModelLoaderGetInfoFn getInfoFn = nullptr;
    ModelLoaderDestroyFn destroyFn = nullptr;

    ~LoaderFunctions() {
        if (soHandle) {
            dlclose(soHandle);
            soHandle = nullptr;
        }
    }

    bool Load() {
        soHandle = dlopen("libdcp_model_loader.so", RTLD_NOW | RTLD_LOCAL);
        if (!soHandle) {
            ERRLOG("[ModelManager] Failed to dlopen libdcp_model_loader.so: %s", dlerror());
            return false;
        }

        initFn = reinterpret_cast<ModelLoaderInitFn>(dlsym(soHandle, "ModelLoaderInit"));
        executeFn = reinterpret_cast<ModelLoaderExecuteFn>(dlsym(soHandle, "ModelLoaderExecute"));
        getInfoFn = reinterpret_cast<ModelLoaderGetInfoFn>(dlsym(soHandle, "ModelLoaderGetInfo"));
        destroyFn = reinterpret_cast<ModelLoaderDestroyFn>(dlsym(soHandle, "ModelLoaderDestroy"));

        if (!initFn || !executeFn || !getInfoFn || !destroyFn) {
            ERRLOG("[ModelManager] dlsym failed: %s", dlerror());
            dlclose(soHandle);
            soHandle = nullptr;
            return false;
        }

        INFOLOG("[ModelManager] Loader functions loaded successfully");
        return true;
    }
};

}  // namespace

int main(int argc, char* argv[])
{
    gflags::SetUsageMessage("dcp_model_manager --model_dir <dir> [--rpc <endpoint>] [--input <json>] ...");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    if (FLAGS_model_dir.empty()) {
        ERRLOG("[ModelManager] --model_dir is required");
        return 1;
    }

    // 1. 加载 loader 并初始化模型
    LoaderFunctions loaderFuncs;
    if (!loaderFuncs.Load()) return 1;

    void* loaderHandle = loaderFuncs.initFn(FLAGS_model_dir.c_str(),
                                             FLAGS_catalog.empty() ? nullptr : FLAGS_catalog.c_str());
    if (!loaderHandle) {
        ERRLOG("[ModelManager] ModelLoaderInit failed for dir=%s", FLAGS_model_dir.c_str());
        return 1;
    }

    LoaderModelInfo info{};
    if (loaderFuncs.getInfoFn(loaderHandle, &info) != 0) {
        ERRLOG("[ModelManager] ModelLoaderGetInfo failed");
        loaderFuncs.destroyFn(loaderHandle);
        return 1;
    }

    INFOLOG("[ModelManager] Model loaded: pluginId=%s algorithms=%d catalogId=%d",
            info.pluginId ? info.pluginId : "(null)",
            info.algorithmCount, info.catalogId);

    // 2. 一次性执行模式
    if (!FLAGS_input.empty()) {
        char* output = nullptr;
        int rc = loaderFuncs.executeFn(loaderHandle, FLAGS_input.c_str(), &output);
        if (rc != 0) {
            ERRLOG("[ModelManager] Execute failed: rc=%d", rc);
            loaderFuncs.destroyFn(loaderHandle);
            return 1;
        }
        if (output) {
            fprintf(stdout, "%s\n", output);
            fflush(stdout);
            free(output);
        }
        loaderFuncs.destroyFn(loaderHandle);
        return 0;
    }

    // 3. RPC/HTTP 服务模式
    if (FLAGS_rpc.empty() && FLAGS_http.empty()) {
        INFOLOG("[ModelManager] No --rpc, --http, or --input specified. Model loaded successfully.");
        INFOLOG("[ModelManager] pluginId=%s algorithms=%d catalogId=%d",
                info.pluginId ? info.pluginId : "(null)",
                info.algorithmCount, info.catalogId);
        loaderFuncs.destroyFn(loaderHandle);
        return 0;
    }

    // 构建 Service（接管 loaderHandle 生命周期）
    dcp::ModelManagerService service(loaderHandle, info,
                                      loaderFuncs.executeFn,
                                      loaderFuncs.destroyFn);
    // 防止 loaderFuncs 析构时重复 dlclose
    loaderFuncs.destroyFn = nullptr;

    brpc::Server server;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("[ModelManager] Failed to add service");
        return 1;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    std::string listenEndpoint = FLAGS_rpc.empty() ? FLAGS_http : FLAGS_rpc;

    if (server.Start(listenEndpoint.c_str(), &opts) != 0) {
        ERRLOG("[ModelManager] Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }
    std::string actualEndpoint = butil::endpoint2str(server.listen_address()).c_str();

    int actualPort = server.listen_address().port;
    INFOLOG("[ModelManager] %s v%s listening on %s",
            info.pluginId ? info.pluginId : "?",
            info.pluginVersion ? info.pluginVersion : "?",
            actualEndpoint.c_str());

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 4. 自注册到 Worker
    std::vector<std::string> algorithms;
    for (int i = 0; i < info.algorithmCount; ++i) {
        if (info.algorithms && info.algorithms[i])
            algorithms.push_back(info.algorithms[i]);
    }

    auto regCtx = dcp::PrepareRegistration(
        info.pluginId ? info.pluginId : "",
        info.pluginVersion ? info.pluginVersion : "",
        info.modelInfoJson ? info.modelInfoJson : "",
        info.catalogId,
        algorithms,
        actualPort,
        FLAGS_register_to);

    if (regCtx) {
        if (!dcp::TryAutoRegister(*regCtx)) {
            std::atomic<bool> stopFlag{false};
            std::thread bgThread(dcp::BackgroundRegister,
                                 std::move(*regCtx), std::ref(stopFlag));
            bgThread.detach();
            server.RunUntilAskedToQuit();
            stopFlag.store(true, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } else {
            server.RunUntilAskedToQuit();
        }
    } else {
        if (!FLAGS_register_to.empty()) {
            WARNLOG("[ModelManager] Auto-registration skipped (no valid --register_to)");
        }
        INFOLOG("[ModelManager] Running standalone (no Worker registration)");
        server.RunUntilAskedToQuit();
    }

    return 0;
}
