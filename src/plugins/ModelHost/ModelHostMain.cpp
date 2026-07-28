/**
 * @file ModelHostMain.cpp
 * @brief ModelHost 进程入口（dcp_model_host）
 *
 * 直接编译进来的 ModelLoader 加载算法包（model_info.json + 第三方预编译 .so），
 * 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
 * 身份由 ModelRegistry 只读查询插件权威数据库（plugin.db）解析得到 plugin_id，
 * route_key = model/<plugin_id>。
 *
 * 使用模式：
 *   独立执行：  --model_dir ./my_model/ --input '{"freq":100}'
 *   brpc 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --rpc :0 --register_to 127.0.0.1:8720
 *   HTTP 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --http :8080
 *   离线校验：  --model_dir ./my_model/ --plugin_db ./data/plugin.db --verify
 *   调试：     gdb --args dcp_model_host --model_dir ./my_model/ --input '...'
 *
 * 启动顺序约束：身份解析成功后才启动 RPC 监听；未知/禁用模型必须在端口对外监听前失败。
 */

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "ModelHostService.h"
#include "RegistrationHelper.h"
#include "Base/Uuid.h"
#include "Log/Log.h"
#include "plugins/ModelHost/Loader/ModelLoader.h"
#include "plugins/ModelHost/Registry/ModelRegistry.h"
#include "plugins/Registration/RegistrationSession.h"

DEFINE_string(model_dir, "", "Algorithm package directory (containing model_info.json)");
DEFINE_string(plugin_db, "", "插件权威数据库（plugin.db）路径；服务/注册/校验模式必传");
DEFINE_string(rpc, "", "RPC listen endpoint (e.g., 0.0.0.0:8721 or :0 for auto-port)");
DEFINE_string(register_to, "", "Worker endpoint for auto-registration (e.g., 127.0.0.1:8720)");
DEFINE_string(http, "", "HTTP listen endpoint (e.g., 0.0.0.0:8080)");
DEFINE_string(input, "", "Input JSON for one-shot execution (outputs to stdout, then exit)");
DEFINE_bool(verify, false, "离线校验模式：仅加载模型并解析身份，输出 plugin_id 或逐字段差异后退出");
DEFINE_string(advertise, "", "Worker 可反连的插件 endpoint；默认使用实际监听地址");

namespace {

/**
 * @brief 校验命令行模式及参数组合
 * @return 参数组合有效时返回 true
 */
bool ValidateCommandLine()
{
    if (FLAGS_model_dir.empty()) {
        ERRLOG("必须提供 --model_dir");
        return false;
    }
    if (!FLAGS_rpc.empty() && !FLAGS_http.empty()) {
        ERRLOG("--rpc 与 --http 不能同时使用");
        return false;
    }

    const bool hasListener = !FLAGS_rpc.empty() || !FLAGS_http.empty();
    const int selectedModeCount =
        static_cast<int>(!FLAGS_input.empty()) + static_cast<int>(FLAGS_verify) + static_cast<int>(hasListener);
    if (selectedModeCount > 1) {
        ERRLOG("--input、--verify 与服务监听模式互斥");
        return false;
    }
    if (!FLAGS_register_to.empty() && !hasListener) {
        ERRLOG("使用 --register_to 时必须同时提供 --rpc 或 --http");
        return false;
    }
    if (!FLAGS_advertise.empty() && FLAGS_register_to.empty()) {
        ERRLOG("使用 --advertise 时必须同时提供 --register_to");
        return false;
    }
    if ((hasListener || FLAGS_verify) && FLAGS_plugin_db.empty()) {
        ERRLOG("服务或校验模式必须提供 --plugin_db");
        return false;
    }
    return true;
}

/**
 * @brief 身份解析（ModelRegistry 查询 plugin.db）
 * @param loader 已加载的模型（提供未规范化原始身份字段）
 * @return 包含身份、状态、字段差异和错误信息的解析结果
 */
dcp::ModelResolutionResult ResolveModelIdentity(const dcp::ModelLoader& loader)
{
    dcp::ModelRegistry registry(FLAGS_plugin_db);
    return registry.Resolve(loader.GetPackageInfo());
}

/**
 * @brief --verify 离线校验：加载模型 + 解析身份，输出结果后由调用方退出
 * @return 解析成功返回 0，失败返回 1
 */
int RunVerify(const dcp::ModelLoader& loader)
{
    const dcp::ModelResolutionResult resolution = ResolveModelIdentity(loader);
    if (resolution.IsResolved()) {
        const std::int64_t pluginId = resolution.identity->pluginId;
        fprintf(stdout, "model_dir=%s\n", FLAGS_model_dir.c_str());
        fprintf(stdout, "plugin_id=%lld\n", static_cast<long long>(pluginId));
        fprintf(stdout, "route_key=model/%lld\n", static_cast<long long>(pluginId));
        fflush(stdout);
        return 0;
    }

    fprintf(stdout, "model_dir=%s\n", FLAGS_model_dir.c_str());
    fprintf(stdout, "verify=FAILED\n");
    if (!resolution.message.empty()) {
        fprintf(stdout, "error=%s\n", resolution.message.c_str());
    }
    for (const auto& difference : resolution.differences) {
        fprintf(stdout, "diff.%s: actual=%s baseline=%s\n", difference.fieldName.c_str(),
                difference.actualValue.c_str(), difference.baselineValue.c_str());
    }
    fflush(stdout);
    return 1;
}

}  // namespace

int main(int argc, char* argv[])
{
    gflags::SetUsageMessage(
        "dcp_model_host --model_dir <dir> [--plugin_db <path>] [--rpc <endpoint>] [--input <json>] [--verify]");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    // 设置日志格式（含源位置、PID、TID）；日志写 stdout，由 dcp-plugins nohup 按实例分文件
    spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%P-%t] [%s:%# %!] %v");

    if (!ValidateCommandLine()) {
        return 1;
    }

    const bool isServiceMode = !FLAGS_rpc.empty() || !FLAGS_http.empty();

    // 1. 加载模型（解析 model_info.json、算 modelName、暴露身份原始字段、dlopen 算法 .so）
    auto loader = dcp::ModelLoader::Load(FLAGS_model_dir);
    if (!loader) {
        ERRLOG("模型加载失败: dir=%s", FLAGS_model_dir.c_str());
        return 1;
    }

    // 在移交所有权给 Service 前拷贝注册/日志所需字段
    const std::string modelName = loader->GetModelName();
    const std::string metadataDigest = loader->GetMetadataDigest();
    const std::string runtimeVersion = loader->GetRuntimeVersion();
    const std::string modelInfoJson = loader->GetModelInfoJson();
    const std::vector<std::string> algorithms = loader->GetAlgorithms();

    INFOLOG("Model loaded: modelName=%s metadataDigest=%s algorithms=%zu", modelName.c_str(), metadataDigest.c_str(),
            algorithms.size());

    // 2. 一次性执行模式（本地执行，不要求 plugin.db）
    if (!FLAGS_input.empty()) {
        std::string output;
        const int executionResult = loader->Execute(FLAGS_input, output);
        if (executionResult != 0) {
            ERRLOG("模型执行失败: return_code=%d", executionResult);
            return 1;
        }
        if (!output.empty()) {
            fprintf(stdout, "%s\n", output.c_str());
            fflush(stdout);
        }
        return 0;
    }

    // 3. --verify 离线校验模式（不监听 RPC、不注册 Worker）
    if (FLAGS_verify) {
        return RunVerify(*loader);
    }

    // 4. 服务/注册模式：身份解析成功后才启动 RPC 监听（未知/禁用模型在端口对外监听前失败）
    if (!isServiceMode) {
        INFOLOG("未指定执行、校验或服务模式，模型加载成功后退出");
        INFOLOG("modelName=%s algorithms=%zu", modelName.c_str(), algorithms.size());
        return 0;
    }

    const dcp::ModelResolutionResult resolution = ResolveModelIdentity(*loader);
    if (!resolution.IsResolved()) {
        ERRLOG("模型身份解析失败: model_dir=%s plugin_db=%s error=%s", FLAGS_model_dir.c_str(), FLAGS_plugin_db.c_str(),
               resolution.message.c_str());
        return 1;
    }
    const std::int64_t pluginId = resolution.identity->pluginId;
    INFOLOG("模型身份解析成功: modelName=%s plugin_id=%lld route_key=model/%lld", modelName.c_str(),
            static_cast<long long>(pluginId), static_cast<long long>(pluginId));

    if (!FLAGS_register_to.empty() && !dcp::IsPluginIdCompatibleWithRegistrationProtocol(pluginId)) {
        ERRLOG("plugin_id 超出 Phase 2 兼容注册协议范围，拒绝启动监听: plugin_id=%lld",
               static_cast<long long>(pluginId));
        return 1;
    }

    const std::string instanceId = dcp::GenerateUuidV4();

    // 构建 Service（接管 loader 所有权）
    dcp::ModelHostService service(std::move(loader), pluginId, instanceId, metadataDigest);

    brpc::Server server;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("向 brpc Server 添加模型服务失败");
        return 1;
    }

    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;

    std::string listenEndpoint = FLAGS_rpc.empty() ? FLAGS_http : FLAGS_rpc;

    if (server.Start(listenEndpoint.c_str(), &serverOptions) != 0) {
        ERRLOG("启动模型服务监听失败: endpoint=%s", listenEndpoint.c_str());
        return 1;
    }
    std::string actualEndpoint = butil::endpoint2str(server.listen_address()).c_str();

    INFOLOG("%s v%s listening on %s", modelName.c_str(), runtimeVersion.c_str(), actualEndpoint.c_str());

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 5. 自注册到 Worker
    const std::string advertisedEndpoint = FLAGS_advertise.empty() ? actualEndpoint : FLAGS_advertise;
    dcp::ModelRegistrationInput registrationInput;
    registrationInput.pluginId = pluginId;
    registrationInput.modelName = modelName;
    registrationInput.runtimeVersion = runtimeVersion;
    registrationInput.metadataDigest = metadataDigest;
    registrationInput.modelInfoJson = modelInfoJson;
    registrationInput.algorithms = algorithms;
    registrationInput.workerEndpoint = FLAGS_register_to;
    registrationInput.instanceId = instanceId;
    registrationInput.advertisedEndpoint = advertisedEndpoint;
    dcp::RegistrationPreparationResult registrationResult = dcp::PrepareRegistration(registrationInput);

    if (registrationResult.IsPrepared()) {
        const dcp::RegistrationContext& registrationContext = *registrationResult.context;
        dcp::RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(registrationContext.registrationRequest);
        sessionOptions.workerEndpoint = registrationContext.workerEndpoint;
        dcp::RegistrationSession registrationSession(std::move(sessionOptions));
        if (!registrationSession.Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: model=%s", registrationContext.modelName.c_str());
        }
        server.RunUntilAskedToQuit();
        registrationSession.Stop();
    } else if (registrationResult.status == dcp::RegistrationPreparationStatus::kNotRequested) {
        INFOLOG("未配置 Worker 注册目标，以独立服务模式运行");
        server.RunUntilAskedToQuit();
    } else {
        ERRLOG("插件注册请求构造失败: %s", registrationResult.message.c_str());
        return 1;
    }

    return 0;
}
