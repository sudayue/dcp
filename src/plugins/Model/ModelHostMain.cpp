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
 *   brpc 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --rpc 127.0.0.1:8721 --register_to 127.0.0.1:8720
 *   HTTP 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --http 0.0.0.0:8080
 *   离线校验：  --model_dir ./my_model/ --plugin_db ./data/plugin.db --verify
 *
 * 启动顺序约束：plugin_id 解析成功后才启动 RPC 监听；未知/禁用模型必须在端口对外监听前失败。
 */

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <brpc/server.h>
#include <gflags/gflags.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "Log/Log.h"
#include "plugins/Core/PluginProcessConfig.h"
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugins/Model/Executor/ModelExecutor.h"
#include "plugins/Model/App/ModelHostApp.h"
#include "plugins/PluginConstants.h"

DEFINE_string(config, "config/dcp.yaml", "Plugin process YAML configuration path");
DEFINE_string(model_dir, "", "Algorithm package directory (containing model_info.json)");
DEFINE_string(plugin_db, "", "插件权威数据库（plugin.db）路径；服务/注册/校验模式必传");
DEFINE_string(rpc, "", "RPC listen endpoint (fixed ip:port; port 0 is forbidden)");
DEFINE_string(register_to, "", "Worker endpoint for auto-registration (e.g., 127.0.0.1:8720)");
DEFINE_string(http, "", "HTTP listen endpoint (e.g., 0.0.0.0:8080)");
DEFINE_string(input, "", "Input JSON for one-shot execution (outputs to stdout, then exit)");
DEFINE_bool(verify, false, "离线校验模式：仅加载模型并解析 plugin_id，输出结果或逐字段差异后退出");
DEFINE_string(advertise, "", "Worker 可反连的固定插件 endpoint；默认与监听地址一致");

namespace {

/**
 * @brief 校验命令行模式及参数组合
 */
bool ValidateCommandLine()
{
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
int RunVerify(const std::string& modelDirectory, const std::string& databasePath)
{
    const VerifyResult verifyResult = RunVerifyDiagnostics(modelDirectory, databasePath);
    if (verifyResult.resolved) {
        fprintf(stdout, "model_dir=%s\n", modelDirectory.c_str());
        fprintf(stdout, "plugin_id=%lld\n", static_cast<long long>(verifyResult.pluginId));
        fprintf(stdout, "route_key=model/%lld\n", static_cast<long long>(verifyResult.pluginId));
        fflush(stdout);
        return 0;
    }

    fprintf(stdout, "model_dir=%s\n", modelDirectory.c_str());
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
        "dcp_model_host --model_dir <dir> [--plugin_db <path>] [--rpc <fixed-endpoint>] "
        "[--register_to <worker>] [--advertise <fixed-endpoint>] [--input <json>] [--verify]");
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%P-%t] [%s:%# %!] %v");

    if (!ValidateCommandLine()) {
        return 1;
    }

    dcp::PluginProcessConfig processConfig;
    std::string configPath = FLAGS_config;
    if (!std::filesystem::exists(configPath) && configPath == "config/dcp.yaml" &&
        std::filesystem::exists("/opt/dcp/conf/dcp.yaml")) {
        configPath = "/opt/dcp/conf/dcp.yaml";
    }
    if (std::filesystem::exists(configPath)) {
        try {
            processConfig = dcp::LoadPluginProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("ModelHost 配置加载失败: %s", error.what());
            return 1;
        }
    }

    // YAML 提供默认值；命令行只覆盖明确给出的字段。
    if (!FLAGS_model_dir.empty()) {
        processConfig.packageDir = FLAGS_model_dir;
    }
    if (!FLAGS_plugin_db.empty()) {
        processConfig.pluginDbPath = FLAGS_plugin_db;
    }
    const std::string cliListener = FLAGS_rpc.empty() ? FLAGS_http : FLAGS_rpc;
    if (!cliListener.empty()) {
        processConfig.listenEndpoint = cliListener;
        processConfig.advertiseEndpoint = FLAGS_advertise.empty() ? cliListener : FLAGS_advertise;
    } else if (!FLAGS_advertise.empty()) {
        processConfig.advertiseEndpoint = FLAGS_advertise;
    }
    if (!FLAGS_register_to.empty()) {
        processConfig.workerEndpoint = FLAGS_register_to;
    }
    if (processConfig.advertiseEndpoint.empty() && !processConfig.listenEndpoint.empty()) {
        processConfig.advertiseEndpoint = processConfig.listenEndpoint;
    }
    if (FLAGS_verify || !FLAGS_input.empty()) {
        // 显式短路径覆盖 YAML 中可能存在的服务默认值，不启动监听或注册会话。
        processConfig.listenEndpoint.clear();
        processConfig.advertiseEndpoint.clear();
        processConfig.workerEndpoint.clear();
    }

    if (processConfig.packageDir.empty()) {
        ERRLOG("必须通过 --model_dir 或 plugin.package_dir 提供模型包目录");
        return 1;
    }
    if ((FLAGS_verify || !processConfig.listenEndpoint.empty()) && processConfig.pluginDbPath.empty()) {
        ERRLOG("服务或校验模式必须通过 --plugin_db 或 plugin.db_path 提供插件权威数据库");
        return 1;
    }
    if (processConfig.listenEndpoint.empty()) {
        if (!FLAGS_register_to.empty()) {
            ERRLOG("使用 --register_to 时必须同时通过 --rpc/--http 或 plugin.listen_endpoint 配置服务监听");
            return 1;
        }
        if (!FLAGS_advertise.empty()) {
            ERRLOG("使用 --advertise 时必须同时通过 --rpc/--http 或 plugin.listen_endpoint 配置服务监听");
            return 1;
        }
        // 无服务监听时走一次性加载路径，不能被全局 Plugin 注册默认值误判为服务模式。
        processConfig.advertiseEndpoint.clear();
        processConfig.workerEndpoint.clear();
    }
    try {
        dcp::ValidatePluginProcessConfig(processConfig);
    } catch (const std::exception& error) {
        ERRLOG("ModelHost 配置无效: %s", error.what());
        return 1;
    }

    dcp::log::Init(processConfig.logging, "./logs/model_host.log");
    const auto finish = [](int result) {
        dcp::log::Shutdown();
        return result;
    };

    // --verify 与单次输入是明确的短路径，不启动 RPC、不创建注册会话。
    if (FLAGS_verify) {
        return finish(RunVerify(processConfig.packageDir, processConfig.pluginDbPath));
    }

    const bool isServiceMode = !processConfig.listenEndpoint.empty();
    if (!isServiceMode) {
        std::string loadError;
        std::unique_ptr<dcp::plugin::PluginIdentityResolver> resolver;
        dcp::plugin::PluginIdentityResolver* resolverPointer = nullptr;
        if (!processConfig.pluginDbPath.empty()) {
            resolver = std::make_unique<dcp::plugin::PluginIdentityResolver>(processConfig.pluginDbPath);
            resolverPointer = resolver.get();
        }
        auto executor = dcp::plugin::ModelExecutor::Load(processConfig.packageDir, resolverPointer, loadError);
        if (!executor) {
            ERRLOG("模型加载失败: dir=%s error=%s", processConfig.packageDir.c_str(), loadError.c_str());
            return finish(1);
        }
        if (!FLAGS_input.empty()) {
            const dcp::plugin::PluginExecuteResult executeResult = executor->Execute(FLAGS_input);
            if (!executeResult.success) {
                ERRLOG("模型执行失败: %s", executeResult.errorMessage.c_str());
                return finish(1);
            }
            if (!executeResult.resultJson.empty()) {
                fprintf(stdout, "%s\n", executeResult.resultJson.c_str());
                fflush(stdout);
            }
        } else {
            INFOLOG("模型加载成功，未选择服务、校验或执行模式: model=%s", executor->ModelName().c_str());
        }
        return finish(0);
    }

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
    dcp::ModelHostApp app(dcp::ModelHostAppOptions{std::move(processConfig)});
    if (!app.Start()) {
        ERRLOG("ModelHost 启动失败");
        return finish(1);
    }
    app.RunUntilAskedToQuit();
    app.Stop();
    return finish(0);
}
