/**
 * @file ModelHostMain.cpp
 * @brief ModelHost 进程入口（dcp_model_host）
 *
 * 使用 ModelExecutor 加载算法包（model_info.json + 第三方预编译 .so），
 * 直接实现 PluginRuntimeService（不经过 IPlugin 桥接）。
 * plugin_id 由 PluginIdentityResolver 只读查询插件权威数据库（plugin.db）得到，
 * route_key = model/<plugin_id>。
 *
 * 使用模式：
 *   独立执行：  --model_dir ./my_model/ --input '{"freq":100}'
 *   brpc 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --rpc :0 --register_to 127.0.0.1:8720
 *   HTTP 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --http :8080
 *   离线校验：  --model_dir ./my_model/ --plugin_db ./data/plugin.db --verify
 *
 * 启动顺序约束：plugin_id 解析成功后才启动 RPC 监听；未知/禁用模型必须在端口对外监听前失败。
 */

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <brpc/server.h>
#include <gflags/gflags.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "plugin_registration.pb.h"
#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/RegistrationSession.h"
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugins/Model/Executor/ModelExecutor.h"
#include "plugins/PluginConstants.h"

DEFINE_string(model_dir, "", "Algorithm package directory (containing model_info.json)");
DEFINE_string(plugin_db, "", "插件权威数据库（plugin.db）路径；服务/注册/校验模式必传");
DEFINE_string(rpc, "", "RPC listen endpoint (e.g., 0.0.0.0:8721 or :0 for auto-port)");
DEFINE_string(register_to, "", "Worker endpoint for auto-registration (e.g., 127.0.0.1:8720)");
DEFINE_string(http, "", "HTTP listen endpoint (e.g., 0.0.0.0:8080)");
DEFINE_string(input, "", "Input JSON for one-shot execution (outputs to stdout, then exit)");
DEFINE_bool(verify, false, "离线校验模式：仅加载模型并解析 plugin_id，输出结果或逐字段差异后退出");
DEFINE_string(advertise, "", "Worker 可反连的插件 endpoint；默认使用实际监听地址");

namespace {

/**
 * @brief 校验命令行模式及参数组合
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

// ===== --verify 离线校验私有实现 =====

struct VerifyFieldDifference
{
    std::string fieldName;
    std::string actualValue;
    std::string baselineValue;
};

struct VerifyResult
{
    bool resolved = false;
    std::int64_t pluginId = 0;
    std::string message;
    std::vector<VerifyFieldDifference> differences;
};

std::string NormalizeVerifyField(const std::string& value)
{
    const auto isSpace = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    };
    std::size_t begin = 0;
    while (begin < value.size() && isSpace(value[begin])) {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin && isSpace(value[end - 1])) {
        --end;
    }
    return value.substr(begin, end - begin);
}

std::string NormalizeVerifyVersion(const std::string& value)
{
    std::string normalized = NormalizeVerifyField(value);
    if (!normalized.empty() && (normalized.front() == 'V' || normalized.front() == 'v')) {
        normalized.erase(0, 1);
    }
    return normalized;
}

std::string ExtractVerifyField(const nlohmann::json& modelJson, const char* key)
{
    if (!modelJson.contains(key)) {
        return "";
    }
    const auto& value = modelJson[key];
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_array()) {
        for (const auto& element : value) {
            if (element.is_string()) {
                return element.get<std::string>();
            }
        }
    }
    return "";
}

/**
 * @brief --verify 离线校验：从 model_info.json 提取六字段并与 plugin.db 对比
 */
VerifyResult RunVerifyDiagnostics(const std::string& modelDir, const std::string& databasePath)
{
    VerifyResult result;

    std::ifstream modelInfoStream(modelDir + "/model_info.json");
    if (!modelInfoStream.is_open()) {
        result.message = "无法打开 model_info.json: " + modelDir;
        return result;
    }
    nlohmann::json modelJson;
    try {
        modelJson = nlohmann::json::parse(modelInfoStream);
    } catch (const std::exception& parseError) {
        result.message = "model_info.json 格式无效: " + std::string(parseError.what());
        return result;
    }

    const std::string name = NormalizeVerifyField(modelJson.value("name", ""));
    std::string modelVersion = ExtractVerifyField(modelJson, "model_version");
    if (modelVersion.empty()) {
        modelVersion = ExtractVerifyField(modelJson, "version");
    }
    modelVersion = NormalizeVerifyVersion(modelVersion);
    const std::string functionType = NormalizeVerifyField(ExtractVerifyField(modelJson, "function_type"));
    const std::string theory = NormalizeVerifyField(ExtractVerifyField(modelJson, "theory"));
    const std::string institution = NormalizeVerifyField(ExtractVerifyField(modelJson, "institution"));
    const std::string operatingSystem = NormalizeVerifyField(ExtractVerifyField(modelJson, "operating_system"));

    sqlite3* database = nullptr;
    if (sqlite3_open_v2(databasePath.c_str(), &database, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        result.message = "插件数据库不存在或无法只读打开: " + databasePath;
        if (database != nullptr) {
            sqlite3_close(database);
        }
        return result;
    }

    sqlite3_stmt* versionStatement = nullptr;
    if (sqlite3_prepare_v2(database, "PRAGMA user_version;", -1, &versionStatement, nullptr) != SQLITE_OK ||
        sqlite3_step(versionStatement) != SQLITE_ROW || sqlite3_column_int(versionStatement, 0) != 3) {
        result.message = "插件数据库 Schema 版本不兼容";
        sqlite3_finalize(versionStatement);
        sqlite3_close(database);
        return result;
    }
    sqlite3_finalize(versionStatement);

    constexpr const char* kResolveSql =
        "SELECT p.plugin_id "
        "FROM plugin_info AS p "
        "JOIN model_info AS m ON m.plugin_id = p.plugin_id "
        "WHERE p.type = 'model' AND p.enabled = 1 "
        "AND p.name = ?1 AND p.version = ?2 "
        "AND m.function_type = ?3 AND m.theory = ?4 "
        "AND m.institution = ?5 AND m.operating_system = ?6;";

    sqlite3_stmt* resolveStatement = nullptr;
    if (sqlite3_prepare_v2(database, kResolveSql, -1, &resolveStatement, nullptr) != SQLITE_OK) {
        result.message = "插件数据库 Schema 不兼容";
        sqlite3_close(database);
        return result;
    }
    sqlite3_bind_text(resolveStatement, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(resolveStatement, 2, modelVersion.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(resolveStatement, 3, functionType.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(resolveStatement, 4, theory.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(resolveStatement, 5, institution.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(resolveStatement, 6, operatingSystem.c_str(), -1, SQLITE_TRANSIENT);

    const int stepResult = sqlite3_step(resolveStatement);
    if (stepResult == SQLITE_ROW) {
        result.resolved = true;
        result.pluginId = sqlite3_column_int64(resolveStatement, 0);
        sqlite3_finalize(resolveStatement);
        sqlite3_close(database);
        return result;
    }
    sqlite3_finalize(resolveStatement);

    // 全字段匹配失败，进行诊断
    constexpr const char* kCandidateSql =
        "SELECT p.enabled, p.version, m.function_type, m.theory, m.institution, m.operating_system "
        "FROM plugin_info AS p "
        "JOIN model_info AS m ON m.plugin_id = p.plugin_id "
        "WHERE p.type = 'model' AND p.name = ?1 "
        "ORDER BY p.plugin_id;";

    sqlite3_stmt* candidateStatement = nullptr;
    if (sqlite3_prepare_v2(database, kCandidateSql, -1, &candidateStatement, nullptr) != SQLITE_OK) {
        result.message = "插件数据库诊断查询准备失败";
        sqlite3_close(database);
        return result;
    }
    sqlite3_bind_text(candidateStatement, 1, name.c_str(), -1, SQLITE_TRANSIENT);

    struct Candidate
    {
        bool enabled = false;
        std::string version;
        std::string functionType;
        std::string theory;
        std::string institution;
        std::string operatingSystem;
    };
    std::vector<Candidate> candidates;
    while (sqlite3_step(candidateStatement) == SQLITE_ROW) {
        Candidate candidate;
        candidate.enabled = sqlite3_column_int(candidateStatement, 0) == 1;
        const auto* versionText = sqlite3_column_text(candidateStatement, 1);
        candidate.version = versionText ? reinterpret_cast<const char*>(versionText) : "";
        const auto* functionTypeText = sqlite3_column_text(candidateStatement, 2);
        candidate.functionType = functionTypeText ? reinterpret_cast<const char*>(functionTypeText) : "";
        const auto* theoryText = sqlite3_column_text(candidateStatement, 3);
        candidate.theory = theoryText ? reinterpret_cast<const char*>(theoryText) : "";
        const auto* institutionText = sqlite3_column_text(candidateStatement, 4);
        candidate.institution = institutionText ? reinterpret_cast<const char*>(institutionText) : "";
        const auto* osText = sqlite3_column_text(candidateStatement, 5);
        candidate.operatingSystem = osText ? reinterpret_cast<const char*>(osText) : "";
        candidates.push_back(std::move(candidate));
    }
    sqlite3_finalize(candidateStatement);
    sqlite3_close(database);

    if (candidates.empty()) {
        result.message = "模型名称未登记: name=" + name;
        return result;
    }

    const Candidate* selected = &candidates.front();
    for (const auto& candidate : candidates) {
        if (candidate.version == modelVersion) {
            selected = &candidate;
            break;
        }
    }

    auto addDiff = [&result](const char* field, const std::string& actual, const std::string& baseline) {
        if (actual != baseline) {
            result.differences.push_back(VerifyFieldDifference{field, actual, baseline});
        }
    };
    addDiff("model_version", modelVersion, selected->version);
    addDiff("function_type", functionType, selected->functionType);
    addDiff("theory", theory, selected->theory);
    addDiff("institution", institution, selected->institution);
    addDiff("operating_system", operatingSystem, selected->operatingSystem);

    if (!selected->enabled) {
        result.message = "模型已禁用: name=" + name + " model_version=" + selected->version;
        return result;
    }

    result.message = "模型字段与数据库基线不一致: name=" + name;
    return result;
}

/**
 * @brief --verify 离线校验：输出结果后由调用方退出
 */
int RunVerify()
{
    const VerifyResult verifyResult = RunVerifyDiagnostics(FLAGS_model_dir, FLAGS_plugin_db);
    if (verifyResult.resolved) {
        fprintf(stdout, "model_dir=%s\n", FLAGS_model_dir.c_str());
        fprintf(stdout, "plugin_id=%lld\n", static_cast<long long>(verifyResult.pluginId));
        fprintf(stdout, "route_key=model/%lld\n", static_cast<long long>(verifyResult.pluginId));
        fflush(stdout);
        return 0;
    }

    fprintf(stdout, "model_dir=%s\n", FLAGS_model_dir.c_str());
    fprintf(stdout, "verify=FAILED\n");
    if (!verifyResult.message.empty()) {
        fprintf(stdout, "error=%s\n", verifyResult.message.c_str());
    }
    for (const auto& difference : verifyResult.differences) {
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

    spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%P-%t] [%s:%# %!] %v");

    if (!ValidateCommandLine()) {
        return 1;
    }

    const bool isServiceMode = !FLAGS_rpc.empty() || !FLAGS_http.empty();

    // --verify 离线校验模式（不加载动态库，仅对比数据库字段）
    if (FLAGS_verify) {
        return RunVerify();
    }

    // 加载模型执行器
    std::string loadError;
    std::unique_ptr<dcp::plugin::PluginIdentityResolver> resolver;
    dcp::plugin::PluginIdentityResolver* resolverPointer = nullptr;
    if (!FLAGS_plugin_db.empty()) {
        resolver = std::make_unique<dcp::plugin::PluginIdentityResolver>(FLAGS_plugin_db);
        resolverPointer = resolver.get();
    }

    auto executor = dcp::plugin::ModelExecutor::Load(FLAGS_model_dir, resolverPointer, loadError);
    if (!executor) {
        if (isServiceMode) {
            ERRLOG("plugin_id 解析失败: model_dir=%s plugin_db=%s error=%s", FLAGS_model_dir.c_str(),
                   FLAGS_plugin_db.c_str(), loadError.c_str());
        } else {
            ERRLOG("模型加载失败: dir=%s error=%s", FLAGS_model_dir.c_str(), loadError.c_str());
        }
        return 1;
    }

    const auto& descriptor = executor->Descriptor();
    const std::string modelName = executor->ModelName();
    const std::string metadataDigest = descriptor.contractDigest;
    const std::string runtimeVersion = executor->RuntimeVersion();
    const std::string modelInfoJson = descriptor.modelInfoJson;
    const std::vector<std::string> algorithms = descriptor.capabilities;

    INFOLOG("Model loaded: modelName=%s metadataDigest=%s algorithms=%zu", modelName.c_str(), metadataDigest.c_str(),
            algorithms.size());

    // 一次性执行模式（本地执行，不要求 plugin.db）
    if (!FLAGS_input.empty()) {
        const dcp::plugin::PluginExecuteResult executeResult = executor->Execute(FLAGS_input);
        if (!executeResult.success) {
            ERRLOG("模型执行失败: %s", executeResult.errorMessage.c_str());
            return 1;
        }
        if (!executeResult.resultJson.empty()) {
            fprintf(stdout, "%s\n", executeResult.resultJson.c_str());
            fflush(stdout);
        }
        return 0;
    }

    // 服务/注册模式
    if (!isServiceMode) {
        INFOLOG("未指定执行、校验或服务模式，模型加载成功后退出");
        INFOLOG("modelName=%s algorithms=%zu", modelName.c_str(), algorithms.size());
        return 0;
    }

    if (descriptor.identity.pluginId <= 0) {
        ERRLOG("plugin_id 解析失败: model_dir=%s plugin_db=%s error=服务模式需要有效的 plugin_id",
               FLAGS_model_dir.c_str(), FLAGS_plugin_db.c_str());
        return 1;
    }
    const std::int64_t pluginId = descriptor.identity.pluginId;
    INFOLOG("plugin_id 解析成功: modelName=%s plugin_id=%lld route_key=model/%lld", modelName.c_str(),
            static_cast<long long>(pluginId), static_cast<long long>(pluginId));

    const std::string instanceId = dcp::GenerateUuidV4();
    const std::string routeKey = "model/" + std::to_string(pluginId);

    dcp::plugin::PluginRuntimeOptions runtimeOptions;
    runtimeOptions.routeKey = routeKey;
    runtimeOptions.instanceId = instanceId;
    runtimeOptions.pluginVersion = runtimeVersion;
    runtimeOptions.maxRunning = executor->MaxConcurrency();
    runtimeOptions.maxQueued = executor->MaxQueueDepth();
    runtimeOptions.maxPayloadBytes = executor->MaxPayloadBytes();
    dcp::plugin::PluginRuntime runtime(std::move(executor), std::move(runtimeOptions));

    brpc::Server server;
    if (server.AddService(&runtime, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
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

    // 自注册到 Worker
    const std::string advertisedEndpoint = FLAGS_advertise.empty() ? actualEndpoint : FLAGS_advertise;

    if (!FLAGS_register_to.empty()) {
        dcp::worker::v1::RegisterPluginRequest registrationRequest;
        registrationRequest.set_route_key(routeKey);
        registrationRequest.set_instance_id(instanceId);
        registrationRequest.set_rpc_endpoint(advertisedEndpoint);
        registrationRequest.set_protocol_version(dcp::kPluginProtocolVersion);
        registrationRequest.set_plugin_version(runtimeVersion);
        registrationRequest.set_metadata_digest(metadataDigest);
        auto* pluginDescriptorProto = registrationRequest.mutable_plugin_descriptor();
        pluginDescriptorProto->set_plugin_id(pluginId);
        pluginDescriptorProto->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
        if (!algorithms.empty()) {
            pluginDescriptorProto->mutable_model()->set_algorithm(algorithms.front());
        }
        registrationRequest.set_model_info_json(modelInfoJson);

        dcp::RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(registrationRequest);
        sessionOptions.workerEndpoint = FLAGS_register_to;
        dcp::RegistrationSession registrationSession(std::move(sessionOptions));
        if (!registrationSession.Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: model=%s", modelName.c_str());
        }
        server.RunUntilAskedToQuit();
        registrationSession.Stop();
    } else {
        INFOLOG("未配置 Worker 注册目标，以独立服务模式运行");
        server.RunUntilAskedToQuit();
    }

    runtime.Stop();
    return 0;
}
