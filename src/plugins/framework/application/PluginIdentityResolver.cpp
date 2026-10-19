/**
 * @file PluginIdentityResolver.cpp
 * @brief 插件静态身份只读查询实现
 */

#include "PluginIdentityResolver.h"

#include <algorithm>
#include <limits>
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
constexpr int kReleaseSchemaVersion = 9;
constexpr std::string_view kReleaseColumns =
    "SELECT p.plugin_id,p.display_name,p.adapter,r.version,"
    "r.external_name,r.external_version,p.function_type,p.model_id "
    "FROM plugin p JOIN plugin_release r ON r.plugin_id=p.plugin_id ";

bool IsValidRegistryText(std::string_view text)
{
    // 字段类型和字节上限已由 ReadText 建立，这里只检查展示文本内容。
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](unsigned char value) { return value >= 32 && value != 127; });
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

bool ReadRelease(sqlite3_stmt* statement, PluginReleaseIdentity& release, std::string& error)
{
    if (!ReadText(statement, 0, 128, release.pluginId, error) ||
        !ReadText(statement, 1, 512, release.displayName, error) ||
        !ReadText(statement, 2, 128, release.adapter, error) || !ReadText(statement, 3, 128, release.version, error)) {
        return false;
    }
    // 身份和版本已在入口校验，并由 SQL 等值条件精确选中；无需重新解析查询键。
    if (!IsValidRegistryText(release.displayName)) {
        error = "插件静态目录展示名称非法";
        return false;
    }
    const bool hasExternalName = sqlite3_column_type(statement, 4) != SQLITE_NULL;
    const bool hasExternalVersion = sqlite3_column_type(statement, 5) != SQLITE_NULL;
    if (hasExternalName != hasExternalVersion || (release.adapter.empty() && hasExternalName) ||
        (release.adapter == "model" && !hasExternalName)) {
        error = "插件静态目录外部模型映射不完整";
        return false;
    }
    if (hasExternalName) {
        std::string name;
        std::string version;
        if (!ReadText(statement, 4, 512, name, error) || !ReadText(statement, 5, 128, version, error) ||
            !IsValidRegistryText(name) || !IsValidPluginVersion(version)) {
            error = "插件静态目录外部模型映射非法";
            return false;
        }
    }
    if (release.adapter == "model") {
        std::string functionType;
        std::string modelId;
        if (!ReadText(statement, 6, 128, functionType, error) || !ReadText(statement, 7, 128, modelId, error)) {
            return false;
        }
        const auto identity = MakeModelPluginId(functionType, modelId);
        if (!identity || identity.value() != "model." + functionType + "." + modelId ||
            identity.value() != release.pluginId) {
            error = "Model 组合身份与静态目录不一致";
            return false;
        }
    } else if (sqlite3_column_type(statement, 6) != SQLITE_NULL || sqlite3_column_type(statement, 7) != SQLITE_NULL) {
        error = "非 Model 身份携带了组合字段";
        return false;
    }
    return true;
}

PluginReleaseResolveResult QueryRelease(
    const std::filesystem::path& path, std::string_view pluginId, std::string_view version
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
        result.message = "插件静态目录 Schema 版本不兼容，期望 9";
        return result;
    }
    schemaVersion.reset();
    std::string sql(kReleaseColumns);
    sql += "WHERE p.plugin_id=? AND r.version=?;";
    auto statement = PrepareStatement(database.get(), sql.c_str(), result.message);
    if (!statement) {
        return result;
    }
    if (sqlite3_bind_text(statement.get(), 1, pluginId.data(), static_cast<int>(pluginId.size()), SQLITE_TRANSIENT) !=
            SQLITE_OK ||
        sqlite3_bind_text(statement.get(), 2, version.data(), static_cast<int>(version.size()), SQLITE_TRANSIENT) !=
            SQLITE_OK) {
        result.message = "插件静态目录查询参数绑定失败";
        return result;
    }
    const int row = sqlite3_step(statement.get());
    if (row == SQLITE_DONE) {
        result.status = IdentityResolveStatus::kNotFound;
        result.message = "指定插件逻辑身份与版本尚未登记";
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
        result.message = finalRow == SQLITE_ROW
                             ? "外部名称与版本映射到多条插件发布记录"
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
    if (pluginId.empty() || pluginId.size() > 128 || !IsValidPluginVersion(version)) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "插件标识或版本非法"};
    }
    return QueryRelease(databasePath, pluginId, version);
}

}  // namespace dcp::plugin
