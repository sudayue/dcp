/**
 * @file PluginIdentityResolver.cpp
 * @brief 插件静态身份只读查询实现
 */

#include "PluginIdentityResolver.h"

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

#include <sqlite3.h>

#include "contracts/PluginContract.h"

namespace dcp::plugin {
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
constexpr int kReleaseSchemaVersion = 10;
constexpr std::size_t kMaxPluginAdapterBytes = 128;
constexpr std::string_view kReleaseColumns =
    "SELECT p.plugin_id,p.display_name,p.adapter,r.version,p.function_type,p.model_id "
    "FROM plugin p JOIN plugin_release r ON r.plugin_id=p.plugin_id ";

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

bool ReadRelease(sqlite3_stmt* statement, PluginReleaseIdentity& release, std::string& error)
{
    if (!ReadText(statement, 0, kMaxPluginIdBytes, release.pluginId, error) ||
        !ReadText(statement, 1, kMaxPluginDisplayNameBytes, release.displayName, error) ||
        !ReadText(statement, 2, kMaxPluginAdapterBytes, release.adapter, error) ||
        !ReadText(statement, 3, kMaxPluginVersionBytes, release.version, error)) {
        return false;
    }
    if (!IsValidPluginVersion(release.version)) {
        error = "插件静态目录发布版本非法";
        return false;
    }
    // 静态目录仍须保持组合字段与正式身份一致，不能以查询命中代替有效目录记录。
    if (release.adapter == "model") {
        if (!ReadText(statement, 4, kMaxModelFunctionTypeBytes, release.functionType, error) ||
            !ReadText(statement, 5, kMaxModelIdBytes, release.modelId, error)) {
            return false;
        }
        const auto identity = MakeModelPluginId(release.functionType, release.modelId);
        if (!identity || identity.value() != "model." + release.functionType + "." + release.modelId ||
            identity.value() != release.pluginId) {
            error = "Model 组合身份与静态目录不一致";
            return false;
        }
    } else if (sqlite3_column_type(statement, 4) != SQLITE_NULL || sqlite3_column_type(statement, 5) != SQLITE_NULL) {
        error = "非 Model 身份携带了组合字段";
        return false;
    }
    return true;
}

PluginReleaseResolveResult QueryRelease(
    const std::filesystem::path& path, std::string_view condition, std::initializer_list<std::string_view> parameters
)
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
    auto schemaVersion = PrepareStatement(database.get(), "PRAGMA user_version;", result.message);
    if (!schemaVersion || sqlite3_step(schemaVersion.get()) != SQLITE_ROW ||
        sqlite3_column_int(schemaVersion.get(), 0) != kReleaseSchemaVersion) {
        result.message = "插件静态目录 Schema 版本不兼容，期望 10";
        return result;
    }
    schemaVersion.reset();
    std::string sql(kReleaseColumns);
    sql += condition;
    auto statement = PrepareStatement(database.get(), sql.c_str(), result.message);
    if (!statement) {
        return result;
    }
    int index = 1;
    for (const auto parameter : parameters) {
        if (sqlite3_bind_text(
                statement.get(), index, parameter.data(), static_cast<int>(parameter.size()), SQLITE_TRANSIENT
            ) != SQLITE_OK) {
            result.message = "插件静态目录查询参数绑定失败";
            return result;
        }
        ++index;
    }
    const int row = sqlite3_step(statement.get());
    if (row == SQLITE_DONE) {
        result.status = IdentityResolveStatus::kNotFound;
        result.message = "插件身份或外部模型类型、名称及版本未匹配登记发布";
        return result;
    }
    if (row != SQLITE_ROW) {
        result.message = "插件静态目录查询失败：" + std::string(sqlite3_errmsg(database.get()));
        return result;
    }
    PluginReleaseIdentity release;
    if (!ReadRelease(statement.get(), release, result.message)) {
        return result;
    }
    const int finalRow = sqlite3_step(statement.get());
    if (finalRow != SQLITE_DONE) {
        if (finalRow == SQLITE_ROW) {
            result.status = IdentityResolveStatus::kAmbiguous;
        }
        result.message = finalRow == SQLITE_ROW
                             ? "插件身份匹配多条发布记录，无法唯一确定身份"
                             : "插件静态目录查询结束检查失败：" + std::string(sqlite3_errmsg(database.get()));
        return result;
    }
    result.status = IdentityResolveStatus::kFound;
    result.release = std::move(release);
    return result;
}

}  // namespace

PluginReleaseResolveResult ResolvePluginRelease(
    const std::filesystem::path& databasePath, std::string_view pluginId, std::string_view version
)
{
    if (pluginId.empty() || pluginId.size() > kMaxPluginIdBytes || !IsValidPluginVersion(version)) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "插件标识或版本非法"};
    }
    return QueryRelease(databasePath, "WHERE p.plugin_id=? AND r.version=?;", {pluginId, version});
}

PluginReleaseResolveResult ResolveModelRelease(
    const std::filesystem::path& databasePath, const ModelReleaseMatch& match
)
{
    const auto& type = match.functionType;
    const bool validType = !type.empty() && type.size() <= kMaxModelFunctionTypeBytes && type.front() >= 'a' &&
                           type.front() <= 'z' && std::all_of(type.begin(), type.end(), [](char character) {
                               return (character >= 'a' && character <= 'z') ||
                                      (character >= '0' && character <= '9') || character == '.' || character == '_' ||
                                      character == '-';
                           });
    if (!validType || match.externalName.empty() || match.externalName.size() > kMaxPluginDisplayNameBytes ||
        match.externalName.find('\0') != std::string::npos || !IsValidPluginVersion(match.externalVersion)) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "Model 类型、外部名称或版本非法"};
    }
    return QueryRelease(
        databasePath, "WHERE p.adapter='model' AND p.function_type=? AND r.external_name=? AND r.external_version=?;",
        {type, match.externalName, match.externalVersion}
    );
}

}  // namespace dcp::plugin
