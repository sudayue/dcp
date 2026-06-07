/**
 * @file PluginHostMain.cpp
 * @brief 通用插件宿主进程入口
 *
 * 用法：dcp_PluginHost <listen_endpoint> <startup_notify_fd> <model_dir> <library>
 *
 * 位置参数（由 PluginProcessLauncher 或 Docker entrypoint 传入）：
 *   argv[1] = listen_endpoint  监听地址（如 0.0.0.0:8721）
 *   argv[2] = startup_notify_fd 启动通知管道写端 fd（-1 表示不需要通知）
 *   argv[3] = model_dir        插件根目录（含 plugin.yaml 或 model_info.json）
 *   argv[4] = library          插件 IPlugin 工厂 .so 路径
 *
 * 自注册（Docker 容器模式）：
 *   从 dcp.yaml 读取 standalone.port，向该地址的 ModelRegistryService 注册。
 *   dcp.yaml 由容器编排层挂载（如 /opt/dcp/conf/dcp.yaml），PluginConstants.h
 *   中定义的候选路径会按优先级依次尝试。
 *
 * 流程：
 * 1. 解析位置参数，双模式加载 PluginManifest
 * 2. dlopen library .so，通过 DCPCreatePlugin 构造 IPlugin 实例
 * 3. 校验 pluginId 一致性，创建 PluginHostService 注册到 brpc Server
 * 4. 动态端口绑定 → 通知父进程
 * 5. 若 dcp.yaml 可用：从 model_dir/model_info.json 计算 model_id → RegisterModel RPC
 * 6. 阻塞服务
 */

#include <dlfcn.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <yaml-cpp/yaml.h>

#include "PluginHostService.h"
#include "plugin/IPlugin.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginMainHelper.h"
#include "plugin/PluginManifest.h"
#include "plugin/PluginUtils.h"
#include "plugin_registry.pb.h"
#include "utils/log.h"

namespace {

/**
 * @brief 从指定目录加载 PluginManifest，支持双模式：
 *        A) plugin.yaml 存在 → LoadPluginManifest()
 *        B) model_info.json 存在 → BuildManifestFromModelJson()
 *
 * @param manifestPath 插件根目录
 * @param library      插件 .so 路径（模式 B 时需要）
 * @param[out] manifest 加载的 manifest
 * @param[out] error    错误信息
 * @return true 成功，false 失败
 */
bool LoadManifestFromPath(const std::string& manifestPath,
                          const std::string& library,
                          dcp::PluginManifest* manifest,
                          std::string* error) {
    std::string yamlPath = manifestPath + "/plugin.yaml";
    if (std::filesystem::exists(yamlPath)) {
        // 模式 A：plugin.yaml 存在（source-built 插件，向后兼容）
        return dcp::LoadPluginManifest(manifestPath, manifest, error);
    }

    if (std::filesystem::exists(manifestPath + "/model_info.json")) {
        // 模式 B：无 plugin.yaml，从 model_info.json 构建（外部 ZIP 插件）
        if (!dcp::BuildManifestFromModelJson(manifestPath, manifest, error)) {
            return false;
        }
        // 库路径由调用者通过参数传入
        manifest->libraryPath = library;
        manifest->hasLibrary = true;
        INFOLOG("[PluginHost] Built manifest from model_info.json: pluginId=%s, algorithms=%zu",
                manifest->pluginId.c_str(), manifest->algorithms.size());
        return true;
    }

    *error = "No plugin.yaml or model_info.json found in " + manifestPath;
    return false;
}

/**
 * @brief dlopen 插件 .so 并调用 DCPCreatePlugin 构造 IPlugin 实例
 *
 * @param library 插件 .so 路径
 * @param manifest 插件 manifest
 * @return IPlugin 的 unique_ptr（使用 DestroyPluginFunc deleter），失败返回 nullptr
 */
dcp::IPlugin* LoadAndInitPlugin(
    const std::string& library,
    const dcp::PluginManifest& manifest,
    dcp::DestroyPluginFunc* outDestroyFn) {

    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        ERRLOG("[PluginHost] dlopen failed: %s", dlerror());
        return nullptr;
    }

    auto createFn = reinterpret_cast<dcp::CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        ERRLOG("[PluginHost] dlsym DCPCreatePlugin failed: %s", dlerror());
        dlclose(handle);
        return nullptr;
    }

    auto destroyFn = reinterpret_cast<dcp::DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        ERRLOG("[PluginHost] dlsym DCPDestroyPlugin failed: %s", dlerror());
        dlclose(handle);
        return nullptr;
    }

    dcp::IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        ERRLOG("[PluginHost] DCPCreatePlugin returned nullptr");
        dlclose(handle);
        return nullptr;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        ERRLOG("[PluginHost] plugin Initialize failed: rc=%d", initRc);
        destroyFn(pluginPtr);
        dlclose(handle);
        return nullptr;
    }

    *outDestroyFn = destroyFn;
    return pluginPtr;
}

/**
 * @brief 尝试从 dcp.yaml 自注册到 Worker（Docker 容器模式）
 *
 * @param manifestPath 插件根目录（含 model_info.json）
 * @param manifest PluginManifest
 * @param actualPort 插件进程实际监听端口
 */
void TryAutoRegisterToWorker(const std::string& manifestPath,
                             const dcp::PluginManifest& manifest,
                             int actualPort) {
    // 查找 dcp.yaml（按 kDcpConfigPaths 定义的优先级）
    std::string configPath;
    for (const auto* path : dcp::kDcpConfigPaths) {
        if (std::filesystem::exists(path)) {
            configPath = path;
            break;
        }
    }

    if (configPath.empty()) {
        return;
    }

    try {
        YAML::Node config = YAML::LoadFile(configPath);
        int workerPort = 0;

        // 仅读 standalone.port（插件自注册走 Worker 层，不直连 Master）
        // TODO: 分布式 Docker 部署时需额外支持 worker.endpoint
        if (config["standalone"] && config["standalone"]["port"]) {
            workerPort = config["standalone"]["port"].as<int>();
        }

        if (workerPort <= 0) {
            return;
        }

        std::string workerEndpoint = "127.0.0.1:" + std::to_string(workerPort);
        std::string modelInfoPath = manifestPath + "/model_info.json";

        INFOLOG("[PluginHost] Worker endpoint from %s: %s", configPath.c_str(),
                workerEndpoint.c_str());

        // 读取 model_info.json
        std::ifstream ifs(modelInfoPath);
        if (!ifs.is_open()) {
            ERRLOG("[PluginHost] Failed to open model_info.json: %s", modelInfoPath.c_str());
            return;
        }

        std::ostringstream oss;
        oss << ifs.rdbuf();
        std::string rawContent = oss.str();

        // 解析为 JSON object 并归一化，确保存入的是合法 JSON（非裸 char string）
        nlohmann::json modelInfoJson;
        try {
            modelInfoJson = nlohmann::json::parse(rawContent);
        } catch (const std::exception& e) {
            ERRLOG("[PluginHost] Failed to parse model_info.json: %s", e.what());
            return;
        }
        std::string normalizedJson = modelInfoJson.dump();

        // 计算 model_id = SHA256(raw)[:12]（与 PluginUtils Zip 路径保持一致）
        std::string pluginId = dcp::ComputeModelId(rawContent);

        // 连接到 Worker
        brpc::Channel regChannel;
        brpc::ChannelOptions regOpts;
        regOpts.protocol = dcp::kPluginProtocol;
        regOpts.connect_timeout_ms = dcp::kPluginConnectTimeoutMs;
        regOpts.timeout_ms = dcp::kPluginConnectTimeoutMs;
        regOpts.max_retry = 2;

        if (regChannel.Init(workerEndpoint.c_str(), &regOpts) != 0) {
            ERRLOG("[PluginHost] Failed to init channel to Worker %s",
                   workerEndpoint.c_str());
            return;
        }

        dcp::standalone::v1::ModelRegistryService_Stub stub(&regChannel);

        dcp::standalone::v1::RegisterModelRequest regReq;
        regReq.set_plugin_id(pluginId);
        regReq.set_id(-1);  // 无 catalog 匹配时 id 无效
        regReq.set_model_version(manifest.pluginVersion);
        regReq.set_port(actualPort);
        regReq.set_model_info_json(normalizedJson);
        for (const auto& algo : manifest.algorithms) {
            regReq.add_functions(algo);
        }

        // 重试几次（Worker 可能稍后才就绪）
        dcp::standalone::v1::RegisterModelResponse regResp;
        brpc::Controller regCntl;
        bool registered = false;

        for (int attempt = 0; attempt < dcp::kPluginRegistrationRetryCount; ++attempt) {
            regCntl.Reset();
            regCntl.set_timeout_ms(dcp::kPluginRegistrationRpcTimeoutMs);
            stub.RegisterModel(&regCntl, &regReq, &regResp, nullptr);

            if (!regCntl.Failed() && regResp.code() == 0) {
                registered = true;
                break;
            }
        }

        if (registered) {
            INFOLOG("[PluginHost] Registered with Worker: model_id=%s port=%d",
                    pluginId.c_str(), actualPort);
        } else {
            ERRLOG("[PluginHost] Failed to register with Worker: %s",
                   regCntl.Failed() ? regCntl.ErrorText().c_str()
                                    : regResp.message().c_str());
        }
    } catch (const YAML::Exception& e) {
        WARNLOG("[PluginHost] Failed to parse %s: %s, skipping auto-registration",
                configPath.c_str(), e.what());
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    // 参数格式: <listen_endpoint> <startup_notify_fd> <manifest_path> <library>
    if (argc < 5) {
        ERRLOG("[PluginHost] Usage: %s <listen_endpoint> <startup_notify_fd>"
               " <manifest_path> <library>",
               argc > 0 ? argv[0] : "dcp_PluginHost");
        return 1;
    }

    std::string listenEndpoint = argv[1];
    int startupNotifyFd = std::stoi(argv[2]);
    std::string manifestPath = argv[3];
    std::string library = argv[4];

    if (library.empty()) {
        ERRLOG("[PluginHost] library is required");
        return 1;
    }

    if (manifestPath.empty()) {
        ERRLOG("[PluginHost] manifest_path is required");
        return 1;
    }

    // 1. 加载 PluginManifest（支持 plugin.yaml / model_info.json 双模式）
    dcp::PluginManifest manifest;
    std::string error;
    if (!LoadManifestFromPath(manifestPath, library, &manifest, &error)) {
        ERRLOG("[PluginHost] Failed to load manifest from %s: %s",
               manifestPath.c_str(), error.c_str());
        return 1;
    }

    // 2. dlopen .so 并构造/初始化 IPlugin
    dcp::DestroyPluginFunc destroyFn = nullptr;
    dcp::IPlugin* pluginPtr = LoadAndInitPlugin(library, manifest, &destroyFn);
    if (!pluginPtr) {
        return 1;
    }
    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 3. 校验 IPlugin 返回的 manifest 与 plugin.yaml 的一致性
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();
    if (runtimeManifest.pluginId != manifest.pluginId) {
        ERRLOG("[PluginHost] plugin_id mismatch: manifest=%s, runtime=%s",
               manifest.pluginId.c_str(), runtimeManifest.pluginId.c_str());
        return 1;
    }

    // 4. 创建服务、启动 brpc Server、通知父进程
    dcp::PluginHostService service(std::move(plugin), runtimeManifest);
    int actualPort = 0;

    // 先创建临时 server 对象来获取实际端口（server 在 StartServerAndNotify 内部 RunUntilAskedToQuit）
    brpc::Server server;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("[PluginHost] Failed to add service");
        return 1;
    }

    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    dcp::StartServerOptions startOpts;
    startOpts.server = &server;
    startOpts.listenEndpoint = listenEndpoint;
    startOpts.options = options;

    std::string actualEndpoint;
    if (!dcp::StartServerWithRetry(startOpts, &actualEndpoint)) {
        ERRLOG("[PluginHost] Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }

    // 通知父进程实际监听地址
    if (startupNotifyFd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(startupNotifyFd, message.data(), message.size()) < 0) {
            ERRLOG("[PluginHost] Failed to report endpoint via fd %d", startupNotifyFd);
            return 1;
        }
        close(startupNotifyFd);
    }

    actualPort = server.listen_address().port;

    INFOLOG("[PluginHost] Plugin %s v%s listening on %s", runtimeManifest.pluginId.c_str(),
            runtimeManifest.pluginVersion.c_str(), actualEndpoint.c_str());

    // 5. 自注册到 Worker（Docker 容器模式，best-effort）
    TryAutoRegisterToWorker(manifestPath, runtimeManifest, actualPort);

    // 6. 阻塞服务
    server.RunUntilAskedToQuit();
    return 0;
}
