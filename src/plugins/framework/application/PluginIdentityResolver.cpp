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

#include "PluginIdentityCatalog.h"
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
constexpr int kIdentitySchemaVersion = 12;
constexpr std::size_t kMaxPluginAdapterBytes = 128;
constexpr std::string_view kIdentityColumns =
    "SELECT plugin_id,display_name,adapter,function_type,model_id FROM plugin ";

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

StatementOwner PrepareBoundStatement(
    sqlite3* database, const char* sql, std::initializer_list<std::string_view> parameters, std::string& error
)
{
    auto statement = PrepareStatement(database, sql, error);
    if (!statement) {
        return nullptr;
    }
    int index = 1;
    for (const auto parameter : parameters) {
        if (sqlite3_bind_text(
                statement.get(), index, parameter.data(), static_cast<int>(parameter.size()), SQLITE_TRANSIENT
            ) != SQLITE_OK) {
            error = "插件静态目录查询参数绑定失败";
            return nullptr;
        }
        ++index;
    }
    return statement;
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

bool ReadIdentity(sqlite3_stmt* statement, PluginIdentity& identity, std::string& error)
{
    if (!ReadText(statement, 0, kMaxPluginIdBytes, identity.pluginId, error) ||
        !ReadText(statement, 1, kMaxPluginDisplayNameBytes, identity.displayName, error) ||
        !ReadText(statement, 2, kMaxPluginAdapterBytes, identity.adapter, error)) {
        return false;
    }
    // 静态目录仍须保持组合字段与正式身份一致，不能以查询命中代替有效目录记录。
    if (identity.adapter == "model") {
        if (!ReadText(statement, 3, kMaxModelFunctionTypeBytes, identity.functionType, error) ||
            !ReadText(statement, 4, kMaxModelIdBytes, identity.modelId, error)) {
            return false;
        }
        const auto combined = MakeModelPluginId(identity.functionType, identity.modelId);
        if (!combined || *combined != "model." + identity.functionType + "." + identity.modelId ||
            *combined != identity.pluginId) {
            error = "Model 组合身份与静态目录不一致";
            return false;
        }
    } else if (sqlite3_column_type(statement, 3) != SQLITE_NULL || sqlite3_column_type(statement, 4) != SQLITE_NULL) {
        error = "非 Model 身份携带了组合字段";
        return false;
    }
    return true;
}

DatabaseOwner OpenDatabase(const std::filesystem::path& path, std::string& error)
{
    sqlite3* rawDatabase = nullptr;
    const int opened = sqlite3_open_v2(path.string().c_str(), &rawDatabase, SQLITE_OPEN_READONLY, nullptr);
    DatabaseOwner database(rawDatabase);
    if (opened != SQLITE_OK) {
        error = "无法只读打开插件静态目录：" + path.string();
        return nullptr;
    }
    sqlite3_busy_timeout(database.get(), 3000);
    // Schema 与身份在同一快照内读取；连接析构时结束只读事务，不写入目录。
    if (sqlite3_exec(database.get(), "BEGIN;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        error = "插件静态目录无法建立只读快照：" + std::string(sqlite3_errmsg(database.get()));
        return nullptr;
    }
    auto schemaVersion = PrepareStatement(database.get(), "PRAGMA user_version;", error);
    if (!schemaVersion || sqlite3_step(schemaVersion.get()) != SQLITE_ROW ||
        sqlite3_column_int(schemaVersion.get(), 0) != kIdentitySchemaVersion) {
        error = "插件静态目录 Schema 版本不兼容，期望 12";
        return nullptr;
    }
    return database;
}

PluginIdentityResolveResult QueryIdentity(
    const std::filesystem::path& path, std::string_view condition, std::initializer_list<std::string_view> parameters
)
{
    PluginIdentityResolveResult result;
    const auto database = OpenDatabase(path, result.message);
    if (!database) {
        return result;
    }
    std::string sql(kIdentityColumns);
    sql += condition;
    auto statement = PrepareBoundStatement(database.get(), sql.c_str(), parameters, result.message);
    if (!statement) {
        return result;
    }
    const int row = sqlite3_step(statement.get());
    if (row == SQLITE_DONE) {
        return {IdentityResolveStatus::kNotFound, std::nullopt, "未匹配插件静态身份"};
    }
    if (row != SQLITE_ROW) {
        result.message = "插件静态身份查询失败：" + std::string(sqlite3_errmsg(database.get()));
        return result;
    }
    PluginIdentity identity;
    if (!ReadIdentity(statement.get(), identity, result.message)) {
        return result;
    }
    const int finalRow = sqlite3_step(statement.get());
    if (finalRow == SQLITE_ROW) {
        return {IdentityResolveStatus::kAmbiguous, std::nullopt, "查询条件匹配多个插件静态身份"};
    }
    if (finalRow != SQLITE_DONE) {
        result.message = "插件静态身份唯一性检查失败：" + std::string(sqlite3_errmsg(database.get()));
        return result;
    }
    result.status = IdentityResolveStatus::kFound;
    result.identity = std::move(identity);
    return result;
}

}  // namespace

const std::filesystem::path& DefaultPluginIdentityPath()
{
    static const std::filesystem::path kIdentityPath("data/db/plugin.db");
    return kIdentityPath;
}

PluginIdentityResolveResult ResolvePluginIdentity(std::string_view pluginId)
{
    return ResolvePluginIdentity(DefaultPluginIdentityPath(), pluginId);
}

PluginIdentityResolveResult ResolveModelIdentity(const ModelIdentityMatch& match)
{
    return ResolveModelIdentity(DefaultPluginIdentityPath(), match);
}

PluginIdentityResolveResult ResolvePluginIdentity(const std::filesystem::path& databasePath, std::string_view pluginId)
{
    if (pluginId.empty() || pluginId.size() > kMaxPluginIdBytes) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "插件标识非法"};
    }
    return QueryIdentity(databasePath, "WHERE plugin_id=?;", {pluginId});
}

PluginIdentityResolveResult ResolveModelIdentity(
    const std::filesystem::path& databasePath, const ModelIdentityMatch& match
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
        match.externalName.find('\0') != std::string::npos) {
        return {IdentityResolveStatus::kInvalidArgument, std::nullopt, "Model 类型或外部名称非法"};
    }
    return QueryIdentity(
        databasePath, "WHERE adapter='model' AND function_type=? AND external_name=?;", {type, match.externalName}
    );
}

}  // namespace dcp::plugin
