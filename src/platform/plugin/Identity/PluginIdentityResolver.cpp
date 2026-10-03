/**
 * @file PluginIdentityResolver.cpp
 * @brief 插件静态身份只读解析器实现
 */

#include "PluginIdentityResolver.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include <sqlite3.h>

namespace dcp::plugin {
PluginIdentityResolver::PluginIdentityResolver(std::filesystem::path databasePath)
    : m_databasePath(std::move(databasePath))
{
}

namespace {

struct DatabaseCloser
{
    void operator()(sqlite3* database) const noexcept { sqlite3_close(database); }
};

struct StatementFinalizer
{
    void operator()(sqlite3_stmt* statement) const noexcept { sqlite3_finalize(statement); }
};

using DatabaseOwner = std::unique_ptr<sqlite3, DatabaseCloser>;
using StatementOwner = std::unique_ptr<sqlite3_stmt, StatementFinalizer>;
constexpr int kReleaseSchemaVersion = 6;
constexpr std::string_view kReleaseColumns =
    "SELECT p.plugin_id,p.display_name,p.source,p.adapter,r.version,r.package_digest,"
    "r.external_name,r.external_version,p.enabled,r.enabled "
    "FROM plugin p JOIN plugin_release r ON r.plugin_id=p.plugin_id ";

bool IsValidRegistryText(std::string_view text, std::size_t maxBytes, bool allowEmpty = false)
{
    if (text.size() > maxBytes || (!allowEmpty && text.empty())) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](unsigned char value) { return value >= 32 && value != 127; });
}

StatementOwner PrepareStatement(sqlite3* database, const char* sql, std::string& error)
{
    sqlite3_stmt* statement = nullptr;
    const int prepared = sqlite3_prepare_v2(database, sql, -1, &statement, nullptr);
    StatementOwner owner(statement);
    if (prepared != SQLITE_OK) {
        error = "插件静态目录语句准备失败：" + std::string(sqlite3_errmsg(database));
        return nullptr;
    }
    return owner;
}

bool ReadText(sqlite3_stmt* statement, int column, std::size_t maxBytes, std::string& text, std::string& error)
{
    if (sqlite3_column_type(statement, column) != SQLITE_TEXT) {
        error = "插件静态目录文本字段类型不正确";
        return false;
    }
    const int size = sqlite3_column_bytes(statement, column);
    if (size < 0 || static_cast<std::size_t>(size) > maxBytes) {
        error = "插件静态目录文本字段超过上限";
        return false;
    }
    const auto* bytes = sqlite3_column_text(statement, column);
    if (bytes == nullptr) {
        error = "插件静态目录文本读取失败";
        return false;
    }
    text.assign(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(size));
    return true;
}

bool ReadRelease(sqlite3_stmt* statement, PluginReleaseIdentity& release, bool& enabled, std::string& error)
{
    std::string source;
    if (!ReadText(statement, 0, 128, release.pluginId, error) ||
        !ReadText(statement, 1, 512, release.displayName, error) || !ReadText(statement, 2, 16, source, error) ||
        !ReadText(statement, 3, 128, release.adapter, error) || !ReadText(statement, 4, 128, release.version, error)) {
        return false;
    }
    if (source == "builtin") {
        release.source = PluginSource::kBuiltin;
    } else if (source == "external") {
        release.source = PluginSource::kExternal;
    } else {
        error = "插件静态目录来源字段非法";
        return false;
    }
    if (!IsValidPluginId(release.pluginId) || !IsValidRegistryText(release.displayName, 512) ||
        !IsValidPluginVersion(release.version) ||
        (release.source == PluginSource::kBuiltin && !release.adapter.empty()) ||
        (release.source == PluginSource::kExternal && !IsValidPluginId(release.adapter))) {
        error = "插件静态目录身份字段非法";
        return false;
    }
    if (sqlite3_column_type(statement, 5) != SQLITE_NULL &&
        (!ReadText(statement, 5, 64, release.packageDigest, error) || !IsValidPackageDigest(release.packageDigest))) {
        error = "插件静态目录包摘要非法";
        return false;
    }
    const bool hasExternalName = sqlite3_column_type(statement, 6) != SQLITE_NULL;
    const bool hasExternalVersion = sqlite3_column_type(statement, 7) != SQLITE_NULL;
    if (hasExternalName != hasExternalVersion || (release.source == PluginSource::kBuiltin && hasExternalName) ||
        (release.adapter == "model" && !hasExternalName)) {
        error = "插件静态目录外部模型映射不完整";
        return false;
    }
    if (hasExternalName) {
        std::string name;
        std::string version;
        if (!ReadText(statement, 6, 512, name, error) || !ReadText(statement, 7, 128, version, error) ||
            !IsValidRegistryText(name, 512) || !IsValidPluginVersion(version)) {
            error = "插件静态目录外部模型映射非法";
            return false;
        }
    }
    for (int column : {8, 9}) {
        const int flag = sqlite3_column_int(statement, column);
        if (sqlite3_column_type(statement, column) != SQLITE_INTEGER || (flag != 0 && flag != 1)) {
            error = "插件静态目录启用字段非法";
            return false;
        }
    }
    enabled = sqlite3_column_int(statement, 8) == 1 && sqlite3_column_int(statement, 9) == 1;
    return true;
}

PluginReleaseResolveResult QueryRelease(const std::filesystem::path& path, bool modelMapping, std::string_view first,
                                        std::string_view second, std::string_view digest)
{
    PluginReleaseResolveResult result;
    sqlite3* rawDatabase = nullptr;
    const int opened = sqlite3_open_v2(path.string().c_str(), &rawDatabase, SQLITE_OPEN_READONLY, nullptr);
    const DatabaseOwner database(rawDatabase);
    if (opened != SQLITE_OK) {
        result.message = "无法只读打开插件静态目录：" + path.string();
        return result;
    }
    sqlite3_busy_timeout(database.get(), 3000);
    auto version = PrepareStatement(database.get(), "PRAGMA user_version;", result.message);
    if (!version || sqlite3_step(version.get()) != SQLITE_ROW ||
        sqlite3_column_int(version.get(), 0) != kReleaseSchemaVersion) {
        result.message = "插件静态目录 Schema 版本不兼容，期望 6";
        return result;
    }
    version.reset();
    std::string sql(kReleaseColumns);
    sql += modelMapping
               ? "WHERE p.source='external' AND p.adapter='model' AND r.external_name=? AND r.external_version=?;"
               : "WHERE p.plugin_id=? AND r.version=?;";
    auto statement = PrepareStatement(database.get(), sql.c_str(), result.message);
    if (!statement) {
        return result;
    }
    if (sqlite3_bind_text(statement.get(), 1, first.data(), static_cast<int>(first.size()), SQLITE_TRANSIENT) !=
            SQLITE_OK ||
        sqlite3_bind_text(statement.get(), 2, second.data(), static_cast<int>(second.size()), SQLITE_TRANSIENT) !=
            SQLITE_OK) {
        result.message = "插件静态目录查询参数绑定失败";
        return result;
    }
    const int row = sqlite3_step(statement.get());
    if (row == SQLITE_DONE) {
        result.status = IdentityResolveStatus::kNotFound;
        result.message = "指定插件或 Model 原名称与版本尚未登记";
        return result;
    }
    if (row != SQLITE_ROW) {
        result.message = "插件静态目录查询失败：" + std::string(sqlite3_errmsg(database.get()));
        return result;
    }
    PluginReleaseIdentity release;
    bool enabled = false;
    if (!ReadRelease(statement.get(), release, enabled, result.message)) {
        return result;
    }
    const int finalRow = sqlite3_step(statement.get());
    if (finalRow != SQLITE_DONE) {
        result.message = finalRow == SQLITE_ROW
                             ? "外部名称与版本映射到多条插件发布记录"
                             : "插件静态目录查询结束检查失败：" + std::string(sqlite3_errmsg(database.get()));
        return result;
    }
    if (!enabled) {
        result.status = IdentityResolveStatus::kDisabled;
        result.message = "插件逻辑身份或指定发布已停用";
        return result;
    }
    if (release.packageDigest.empty()) {
        result.status = IdentityResolveStatus::kDigestUnbound;
        result.message = "指定发布尚未登记实际包摘要";
        return result;
    }
    if (release.packageDigest != digest) {
        result.status = IdentityResolveStatus::kDigestMismatch;
        result.message = "实际包摘要与登记发布不一致";
        return result;
    }
    result.status = IdentityResolveStatus::kFound;
    result.release = std::move(release);
    return result;
}

}  // namespace

PluginReleaseResolveResult PluginIdentityResolver::Resolve(std::string_view pluginId, std::string_view version,
                                                           std::string_view packageDigest) const
{
    if (!IsValidPluginId(pluginId) || !IsValidPluginVersion(version) || !IsValidPackageDigest(packageDigest)) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "插件标识、版本或包摘要非法"};
    }
    return QueryRelease(m_databasePath, false, pluginId, version, packageDigest);
}

PluginReleaseResolveResult PluginIdentityResolver::ResolveModel(std::string_view externalName,
                                                                std::string_view externalVersion,
                                                                std::string_view packageDigest) const
{
    if (!IsValidRegistryText(externalName, 512) || !IsValidPluginVersion(externalVersion) ||
        !IsValidPackageDigest(packageDigest)) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "外部 Model 名称、版本或包摘要非法"};
    }
    return QueryRelease(m_databasePath, true, externalName, externalVersion, packageDigest);
}

}  // namespace dcp::plugin
