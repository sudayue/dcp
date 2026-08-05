/**
 * @file PluginIdentityResolver.cpp
 * @brief 插件静态身份只读解析器实现
 */

#include "PluginIdentityResolver.h"

#include <string>
#include <utility>

#include <sqlite3.h>

namespace dcp::plugin {
namespace {

constexpr int kSupportedSchemaVersion = 4;

constexpr const char* kResolveSql =
    "SELECT plugin_id, enabled FROM plugin "
    "WHERE plugin_type = ? AND name = ? AND package_version = ?;";

/**
 * @brief 将 PluginKind 映射为数据库 type 列值
 */
const char* KindToDbType(PluginKind kind)
{
    switch (kind) {
        case PluginKind::kModel:
            return "model";
        case PluginKind::kHost:
            return "host";
    }
    return "model";
}

/**
 * @brief 将 PluginKind 映射为中文诊断前缀
 */
const char* KindToLabel(PluginKind kind)
{
    switch (kind) {
        case PluginKind::kModel:
            return "模型";
        case PluginKind::kHost:
            return "Host";
    }
    return "插件";
}

}  // namespace

PluginIdentityResolver::PluginIdentityResolver(std::filesystem::path databasePath)
    : m_databasePath(std::move(databasePath))
{
}

IdentityResolveResult PluginIdentityResolver::Resolve(PluginKind kind, std::string_view name,
                                                      std::string_view packageVersion) const
{
    IdentityResolveResult result;

    sqlite3* database = nullptr;
    const int openResult =
        sqlite3_open_v2(m_databasePath.string().c_str(), &database, SQLITE_OPEN_READONLY, nullptr);
    if (openResult != SQLITE_OK) {
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "无法只读打开插件数据库: " + m_databasePath.string();
        if (database != nullptr) {
            sqlite3_close(database);
        }
        return result;
    }

    sqlite3_exec(database, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);

    int userVersion = 0;
    {
        sqlite3_stmt* versionStatement = nullptr;
        if (sqlite3_prepare_v2(database, "PRAGMA user_version;", -1, &versionStatement, nullptr) != SQLITE_OK ||
            sqlite3_step(versionStatement) != SQLITE_ROW) {
            sqlite3_finalize(versionStatement);
            sqlite3_close(database);
            result.status = IdentityResolveStatus::kDatabaseError;
            result.message = "无法读取插件数据库 Schema 版本: " + m_databasePath.string();
            return result;
        }
        userVersion = sqlite3_column_int(versionStatement, 0);
        sqlite3_finalize(versionStatement);
    }
    if (userVersion != kSupportedSchemaVersion) {
        sqlite3_close(database);
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "插件数据库 Schema 版本不兼容: user_version=" + std::to_string(userVersion) +
                         "，期望 " + std::to_string(kSupportedSchemaVersion);
        return result;
    }

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, kResolveSql, -1, &statement, nullptr) != SQLITE_OK) {
        const std::string errorMessage = sqlite3_errmsg(database);
        sqlite3_close(database);
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "插件数据库语句准备失败: " + errorMessage;
        return result;
    }

    const std::string nameStr(name);
    const std::string versionStr(packageVersion);
    sqlite3_bind_text(statement, 1, KindToDbType(kind), -1, SQLITE_STATIC);
    sqlite3_bind_text(statement, 2, nameStr.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 3, versionStr.c_str(), -1, SQLITE_TRANSIENT);

    const int stepResult = sqlite3_step(statement);
    if (stepResult == SQLITE_DONE) {
        sqlite3_finalize(statement);
        sqlite3_close(database);
        result.status = IdentityResolveStatus::kNotFound;
        result.message = std::string(KindToLabel(kind)) + " 未登记: name=" + nameStr +
                         " version=" + versionStr;
        return result;
    }
    if (stepResult != SQLITE_ROW) {
        const std::string errorMessage = sqlite3_errmsg(database);
        sqlite3_finalize(statement);
        sqlite3_close(database);
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "插件数据库查询失败: " + errorMessage;
        return result;
    }

    const std::int64_t pluginId = sqlite3_column_int64(statement, 0);
    const int enabled = sqlite3_column_int(statement, 1);

    const int finalStep = sqlite3_step(statement);
    const std::string finalError = finalStep == SQLITE_DONE ? "" : sqlite3_errmsg(database);
    sqlite3_finalize(statement);
    sqlite3_close(database);

    if (finalStep == SQLITE_ROW) {
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "插件数据库返回了重复的身份记录";
        return result;
    }
    if (finalStep != SQLITE_DONE) {
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "插件数据库重复记录检查失败: " + finalError;
        return result;
    }

    if (pluginId <= 0) {
        result.status = IdentityResolveStatus::kDatabaseError;
        result.message = "解析到的 plugin_id 非法（必须大于 0）: " + std::to_string(pluginId);
        return result;
    }

    if (enabled != 1) {
        result.status = IdentityResolveStatus::kDisabled;
        result.message = std::string(KindToLabel(kind)) + " 已禁用: name=" + nameStr +
                         " version=" + versionStr;
        return result;
    }

    PluginIdentity identity;
    identity.pluginId = pluginId;
    identity.kind = kind;
    identity.name = nameStr;
    identity.packageVersion = versionStr;

    result.status = IdentityResolveStatus::kFound;
    result.identity = std::move(identity);
    return result;
}

IdentityVersionsResult PluginIdentityResolver::ListVersions(PluginKind kind, std::string_view name) const
{
    IdentityVersionsResult result;
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(m_databasePath.string().c_str(), &database, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        result.message = "无法只读打开插件数据库: " + m_databasePath.string();
        if (database != nullptr) {
            sqlite3_close(database);
        }
        return result;
    }

    sqlite3_stmt* versionStatement = nullptr;
    if (sqlite3_prepare_v2(database, "PRAGMA user_version;", -1, &versionStatement, nullptr) != SQLITE_OK ||
        sqlite3_step(versionStatement) != SQLITE_ROW) {
        sqlite3_finalize(versionStatement);
        sqlite3_close(database);
        result.message = "无法读取插件数据库 Schema 版本: " + m_databasePath.string();
        return result;
    }
    const int userVersion = sqlite3_column_int(versionStatement, 0);
    sqlite3_finalize(versionStatement);
    if (userVersion != kSupportedSchemaVersion) {
        sqlite3_close(database);
        result.message = "插件数据库 Schema 版本不兼容: user_version=" + std::to_string(userVersion) +
                         "，期望 " + std::to_string(kSupportedSchemaVersion);
        return result;
    }

    constexpr const char* kVersionsSql =
        "SELECT package_version FROM plugin WHERE plugin_type=? AND name=? ORDER BY plugin_id;";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, kVersionsSql, -1, &statement, nullptr) != SQLITE_OK) {
        result.message = "插件数据库版本查询准备失败: " + std::string(sqlite3_errmsg(database));
        sqlite3_close(database);
        return result;
    }
    const std::string nameString(name);
    sqlite3_bind_text(statement, 1, KindToDbType(kind), -1, SQLITE_STATIC);
    sqlite3_bind_text(statement, 2, nameString.c_str(), -1, SQLITE_TRANSIENT);

    int stepResult = SQLITE_ROW;
    while ((stepResult = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* version = sqlite3_column_text(statement, 0);
        result.versions.emplace_back(version == nullptr ? "" : reinterpret_cast<const char*>(version));
    }
    if (stepResult != SQLITE_DONE) {
        result.message = "插件数据库版本查询失败: " + std::string(sqlite3_errmsg(database));
        sqlite3_finalize(statement);
        sqlite3_close(database);
        return result;
    }
    sqlite3_finalize(statement);
    sqlite3_close(database);

    if (result.versions.empty()) {
        result.status = IdentityResolveStatus::kNotFound;
        result.message = std::string(KindToLabel(kind)) + "名称未登记: name=" + nameString;
        return result;
    }
    result.status = IdentityResolveStatus::kFound;
    return result;
}

}  // namespace dcp::plugin
