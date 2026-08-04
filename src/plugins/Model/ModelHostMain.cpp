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
 *   brpc 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db
 *               --rpc 127.0.0.1:8721 --register_to 127.0.0.1:8720
 *   HTTP 服务： --model_dir ./my_model/ --plugin_db ./data/plugin.db --http 0.0.0.0:8080
 *   离线校验：  --model_dir ./my_model/ --plugin_db ./data/plugin.db --verify
 *
 * 启动顺序约束：plugin_id 解析成功后才启动 RPC 监听；
 * 未知或禁用模型必须在端口对外监听前失败。
 */

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <exception>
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
DEFINE_bool(verify, false, "离线校验模式：校验静态身份并解析 plugin_id，失败时输出版本差异");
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
 * @brief --verify 离线校验：校验模型包静态身份并解析 plugin_id
 *
 * Schema v4 只保存 type/name/package_version/enabled。function_type、theory、
 * institution 与 operating_system 属于模型包自身元数据，不再与 plugin.db 重复保存。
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
    if (name.empty() || modelVersion.empty()) {
        result.message = "model_info.json 缺少有效 name 或 model_version";
        return result;
    }

    dcp::plugin::PluginIdentityResolver resolver(databasePath);
    const auto identity = resolver.Resolve(dcp::plugin::PluginKind::kModel, name, modelVersion);
    switch (identity.status) {
        case dcp::plugin::IdentityResolveStatus::kFound:
            result.resolved = true;
            result.pluginId = identity.identity->pluginId;
            return result;
        case dcp::plugin::IdentityResolveStatus::kDisabled:
            result.message = "模型已禁用: name=" + name + " model_version=" + modelVersion;
            return result;
        case dcp::plugin::IdentityResolveStatus::kDatabaseError:
            result.message = identity.message;
            return result;
        case dcp::plugin::IdentityResolveStatus::kNotFound:
            break;
    }

    // 精确身份未找到时，只查询同名静态身份用于版本差异诊断。
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(databasePath.c_str(), &database, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        result.message = "插件数据库不存在或无法只读打开: " + databasePath;
        if (database != nullptr) {
            sqlite3_close(database);
        }
        return result;
    }

    constexpr const char* kCandidateSql =
        "SELECT package_version FROM plugin "
        "WHERE plugin_type='model' AND name=? ORDER BY plugin_id;";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, kCandidateSql, -1, &statement, nullptr) != SQLITE_OK) {
        const std::string errorMessage = sqlite3_errmsg(database);
        sqlite3_close(database);
        result.message = "插件数据库版本诊断失败: " + errorMessage;
        return result;
    }
    sqlite3_bind_text(statement, 1, name.c_str(), -1, SQLITE_TRANSIENT);

    const int stepResult = sqlite3_step(statement);
    if (stepResult == SQLITE_DONE) {
        sqlite3_finalize(statement);
        sqlite3_close(database);
        result.message = "模型名称未登记: name=" + name;
        return result;
    }
    if (stepResult != SQLITE_ROW) {
        const std::string errorMessage = sqlite3_errmsg(database);
        sqlite3_finalize(statement);
        sqlite3_close(database);
        result.message = "插件数据库版本诊断失败: " + errorMessage;
        return result;
    }

    const auto* versionText = sqlite3_column_text(statement, 0);
    const std::string baselineVersion =
        versionText == nullptr ? "" : reinterpret_cast<const char*>(versionText);
    sqlite3_finalize(statement);
    sqlite3_close(database);

    result.differences.push_back(
        VerifyFieldDifference{"model_version", modelVersion, baselineVersion});
    result.message = "模型版本未登记: name=" + name + " model_version=" + modelVersion;
    return result;
}

/**
 * @brief --verify 离线校验：输出结果后由调用方退出
 */
int RunVerify(const std::string& modelDirectory, const std::string& databasePath)
{
    dcp::plugin::PluginIdentityResolver resolver(databasePath);
    std::string packageError;
    auto executor = dcp::plugin::ModelExecutor::Load(modelDirectory, &resolver, packageError);
    if (executor != nullptr) {
        const std::int64_t pluginId = executor->Descriptor().identity.pluginId;
        fprintf(stdout, "model_dir=%s\n", modelDirectory.c_str());
        fprintf(stdout, "plugin_id=%lld\n", static_cast<long long>(pluginId));
        fprintf(stdout, "route_key=model/%lld\n", static_cast<long long>(pluginId));
        fflush(stdout);
        return 0;
    }

    VerifyResult verifyResult = RunVerifyDiagnostics(modelDirectory, databasePath);
    if (verifyResult.resolved) {
        verifyResult.resolved = false;
        verifyResult.message = "模型包校验失败: " + packageError;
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
        "dcp_model_host --config=<instance.yaml> [--verify]，或 "
        "--model_dir <dir> [--plugin_db <path>] [--rpc <fixed-endpoint>] "
        "[--register_to <worker>] [--advertise <fixed-endpoint>] "
        "[--input <json>] [--verify]");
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
            ERRLOG(
                "使用 --register_to 时必须同时通过 --rpc/--http "
                "或 plugin.listen_endpoint 配置服务监听");
            return 1;
        }
        if (!FLAGS_advertise.empty()) {
            ERRLOG(
                "使用 --advertise 时必须同时通过 --rpc/--http "
                "或 plugin.listen_endpoint 配置服务监听");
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
            INFOLOG(
                "模型加载成功，未选择服务、校验或执行模式: model=%s",
                executor->ModelName().c_str());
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
