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

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <openssl/sha.h>

#include <yaml-cpp/yaml.h>

#include "PluginHostService.h"
#include "plugin/IPlugin.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginMainHelper.h"
#include "plugin/PluginManifest.h"
#include "plugin_registry.pb.h"
#include "utils/log.h"

int main(int argc, char* argv[]) {
    // argv[0] = executable path
    // argv[1] = listen_endpoint
    // argv[2] = startup_notify_fd
    // argv[3] = manifest_path
    // argv[4] = library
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

    // 加载 PluginManifest — 支持两种模式
    dcp::PluginManifest manifest;
    if (!manifestPath.empty()) {
        std::string error;
        std::string yamlPath = manifestPath + "/plugin.yaml";
        if (std::filesystem::exists(yamlPath)) {
            // 模式 A：plugin.yaml 存在（source-built 插件，向后兼容）
            if (!dcp::LoadPluginManifest(manifestPath, &manifest, &error)) {
                ERRLOG("[PluginHost] Failed to load manifest from %s: %s",
                       manifestPath.c_str(), error.c_str());
                return 1;
            }
        } else if (std::filesystem::exists(manifestPath + "/model_info.json")) {
            // 模式 B：无 plugin.yaml，从 model_info.json 构建（外部 ZIP 插件）
            if (!dcp::BuildManifestFromModelJson(manifestPath, &manifest, &error)) {
                ERRLOG("[PluginHost] Failed to build manifest from model_info.json: %s",
                       error.c_str());
                return 1;
            }
            // 库路径由调用者通过 argv[4] 传入
            manifest.libraryPath = library;
            manifest.hasLibrary = true;
            INFOLOG("[PluginHost] Built manifest from model_info.json: pluginId=%s, algorithms=%zu",
                    manifest.pluginId.c_str(), manifest.algorithms.size());
        } else {
            ERRLOG("[PluginHost] No plugin.yaml or model_info.json found in %s",
                   manifestPath.c_str());
            return 1;
        }
    } else {
        ERRLOG("[PluginHost] manifest_path is required");
        return 1;
    }

    // dlopen 插件 .so
    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        ERRLOG("[PluginHost] dlopen failed: %s", dlerror());
        return 1;
    }

    auto createFn = reinterpret_cast<dcp::CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        ERRLOG("[PluginHost] dlsym DCPCreatePlugin failed: %s", dlerror());
        dlclose(handle);
        return 1;
    }

    auto destroyFn = reinterpret_cast<dcp::DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        ERRLOG("[PluginHost] dlsym DCPDestroyPlugin failed: %s", dlerror());
        dlclose(handle);
        return 1;
    }

    dcp::IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        ERRLOG("[PluginHost] DCPCreatePlugin returned nullptr");
        dlclose(handle);
        return 1;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        ERRLOG("[PluginHost] plugin Initialize failed: rc=%d", initRc);
        destroyFn(pluginPtr);
        dlclose(handle);
        return 1;
    }

    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 校验 IPlugin 返回的 manifest 与 plugin.yaml 的一致性
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();
    if (runtimeManifest.pluginId != manifest.pluginId) {
        ERRLOG("[PluginHost] plugin_id mismatch: manifest=%s, runtime=%s",
               manifest.pluginId.c_str(), runtimeManifest.pluginId.c_str());
        return 1;
    }

    // 创建 brpc 服务（使用运行时 manifest，算法名以插件实际注册的为准）
    brpc::Server server;
    dcp::PluginHostService service(std::move(plugin), runtimeManifest);
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("[PluginHost] Failed to add service");
        return 1;
    }

    // 启动 brpc Server（动态端口时轮询空闲端口）
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    std::string actualEndpoint;
    if (!dcp::StartServerWithRetry(&server, listenEndpoint, options, &actualEndpoint)) {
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

    const int actualPort = server.listen_address().port;

    INFOLOG("[PluginHost] Plugin %s v%s listening on %s", runtimeManifest.pluginId.c_str(),
            runtimeManifest.pluginVersion.c_str(), actualEndpoint.c_str());

    // ========== 自注册到 Worker（Docker 容器模式） ==========
    // 从 dcp.yaml 读取 standalone.port（或 master.port）作为 Worker 注册地址，
    // 从 model_dir/model_info.json 计算 model_id 并自动注册。
    // dcp.yaml 候选路径由 PluginConstants::kDcpConfigPaths 定义。
    std::string configPath;
    for (const auto* path : dcp::kDcpConfigPaths) {
        if (std::filesystem::exists(path)) {
            configPath = path;
            break;
        }
    }

    if (!configPath.empty()) {
        try {
            YAML::Node config = YAML::LoadFile(configPath);
            int workerPort = 0;

            // standalone 模式优先（Worker 组件同在 standalone 进程中）
            if (config["standalone"] && config["standalone"]["port"]) {
                workerPort = config["standalone"]["port"].as<int>();
            }
            // master 模式备选（纯 Master 部署，无 Worker 独立端口时）
            if (workerPort == 0 && config["master"] && config["master"]["port"]) {
                workerPort = config["master"]["port"].as<int>();
            }

            if (workerPort > 0) {
                std::string workerEndpoint = "127.0.0.1:" + std::to_string(workerPort);
                std::string modelInfoPath = manifestPath + "/model_info.json";

                INFOLOG("[PluginHost] Worker endpoint from %s: %s", configPath.c_str(),
                        workerEndpoint.c_str());

                // 读取 model_info.json
                std::ifstream ifs(modelInfoPath);
                if (!ifs.is_open()) {
                    ERRLOG("[PluginHost] Failed to open model_info.json: %s", modelInfoPath.c_str());
                } else {
                    std::ostringstream oss;
                    oss << ifs.rdbuf();
                    std::string jsonContent = oss.str();

                    // 计算 model_id = SHA256(json)[:12]
                    unsigned char hash[SHA256_DIGEST_LENGTH];
                    SHA256(reinterpret_cast<const unsigned char*>(jsonContent.data()),
                           jsonContent.size(), hash);

                    char modelId[32];
                    for (int i = 0; i < 6; ++i) {  // 前 12 hex 位
                        snprintf(modelId + i * 2, 3, "%02x", hash[i]);
                    }
                    modelId[12] = '\0';

                    // 连接到 Worker
                    brpc::Channel regChannel;
                    brpc::ChannelOptions regOpts;
                    regOpts.protocol = dcp::kPluginProtocol;
                    regOpts.connect_timeout_ms = 3000;
                    regOpts.timeout_ms = 5000;
                    regOpts.max_retry = 2;

                    if (regChannel.Init(workerEndpoint.c_str(), &regOpts) != 0) {
                        ERRLOG("[PluginHost] Failed to init channel to Worker %s",
                               workerEndpoint.c_str());
                    } else {
                        dcp::standalone::v1::ModelRegistryService_Stub stub(&regChannel);

                        dcp::standalone::v1::RegisterModelRequest regReq;
                        regReq.set_model_id(modelId);
                        regReq.set_model_version(runtimeManifest.pluginVersion);
                        regReq.set_port(actualPort);
                        for (const auto& algo : runtimeManifest.algorithms) {
                            regReq.add_functions(algo);
                        }

                        dcp::standalone::v1::RegisterModelResponse regResp;
                        brpc::Controller regCntl;

                        // 重试几次（Worker 可能稍后才就绪）
                        bool registered = false;
                        for (int attempt = 0; attempt < 5; ++attempt) {
                            regCntl.Reset();
                            regCntl.set_timeout_ms(3000);
                            stub.RegisterModel(&regCntl, &regReq, &regResp, nullptr);

                            if (!regCntl.Failed() && regResp.code() == 0) {
                                registered = true;
                                break;
                            }
                        }

                        if (registered) {
                            INFOLOG("[PluginHost] Registered with Worker: model_id=%s port=%d",
                                    modelId, actualPort);
                        } else {
                            ERRLOG("[PluginHost] Failed to register with Worker: %s",
                                   regCntl.Failed() ? regCntl.ErrorText().c_str()
                                                    : regResp.message().c_str());
                        }
                    }
                }
            }
        } catch (const YAML::Exception& e) {
            WARNLOG("[PluginHost] Failed to parse %s: %s, skipping auto-registration",
                    configPath.c_str(), e.what());
        }
    }

    server.RunUntilAskedToQuit();
    return 0;
}
