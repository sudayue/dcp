/**
 * @file HostRegistry.cpp
 * @brief Host Plugin 权威身份只读解析实现
 */

#include "HostRegistry.h"

#include <memory>
#include <utility>

#include <sqlite3.h>

namespace dcp {
namespace {

constexpr int kSupportedSchemaVersion = 3;

HostResolutionResult Failure(HostResolutionStatus status, std::string message)
{
    HostResolutionResult result;
    result.status = status;
    result.message = std::move(message);
    return result;
}

}  // namespace

bool HostResolutionResult::IsResolved() const
{
    return status == HostResolutionStatus::kResolved && identity.has_value() && identity->pluginId > 0 &&
           identity->pluginType == "host" && !identity->name.empty() && !identity->version.empty() &&
           identity->routeKey == "host/" + std::to_string(identity->pluginId);
}

HostRegistry::HostRegistry(std::string databasePath) : m_databasePath(std::move(databasePath)) {}

HostResolutionResult HostRegistry::Resolve(const std::string& name, const std::string& version) const
{
    if (name.empty() || version.empty()) {
        return Failure(HostResolutionStatus::kNotRegistered, "Host 名称和版本不能为空");
    }

    sqlite3* rawDatabase = nullptr;
    const int openResult = sqlite3_open_v2(m_databasePath.c_str(), &rawDatabase, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, &sqlite3_close);
    if (openResult != SQLITE_OK || rawDatabase == nullptr) {
        return Failure(HostResolutionStatus::kDatabaseUnavailable, "无法只读打开插件数据库: " + m_databasePath);
    }

    sqlite3_stmt* rawVersionStatement = nullptr;
    if (sqlite3_prepare_v2(database.get(), "PRAGMA user_version;", -1, &rawVersionStatement, nullptr) != SQLITE_OK) {
        return Failure(HostResolutionStatus::kSchemaIncompatible, "无法读取插件数据库 Schema 版本");
    }
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> versionStatement(rawVersionStatement, &sqlite3_finalize);
    if (sqlite3_step(versionStatement.get()) != SQLITE_ROW ||
        sqlite3_column_int(versionStatement.get(), 0) != kSupportedSchemaVersion) {
        return Failure(HostResolutionStatus::kSchemaIncompatible, "插件数据库 Schema 版本不兼容");
    }

    constexpr const char* kResolveSql =
        "SELECT plugin_id, enabled FROM plugin_info WHERE type='host' AND name=?1 AND version=?2;";
    sqlite3_stmt* rawStatement = nullptr;
    if (sqlite3_prepare_v2(database.get(), kResolveSql, -1, &rawStatement, nullptr) != SQLITE_OK) {
        return Failure(HostResolutionStatus::kSchemaIncompatible, "插件数据库缺少 Host 身份查询结构");
    }
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(rawStatement, &sqlite3_finalize);
    sqlite3_bind_text(statement.get(), 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement.get(), 2, version.c_str(), -1, SQLITE_TRANSIENT);
    const int stepResult = sqlite3_step(statement.get());
    if (stepResult == SQLITE_DONE) {
        return Failure(HostResolutionStatus::kNotRegistered, "Host 未登记: name=" + name + " version=" + version);
    }
    if (stepResult != SQLITE_ROW) {
        return Failure(HostResolutionStatus::kQueryFailed, "Host 身份查询失败");
    }
    if (sqlite3_column_int(statement.get(), 1) != 1) {
        return Failure(HostResolutionStatus::kDisabled, "Host 已禁用: name=" + name + " version=" + version);
    }
    const std::int64_t pluginId = sqlite3_column_int64(statement.get(), 0);
    if (pluginId <= 0) {
        return Failure(HostResolutionStatus::kInvalidPluginId, "Host plugin_id 必须为正数");
    }

    HostResolutionResult result;
    result.status = HostResolutionStatus::kResolved;
    result.identity = HostIdentity{pluginId, "host", name, version, "host/" + std::to_string(pluginId)};
    return result;
}

}  // namespace dcp
