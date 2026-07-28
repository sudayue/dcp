/**
 * @file ModelRegistry.cpp
 * @brief 模型身份只读解析实现
 */

#include "ModelRegistry.h"

#include <string>
#include <utility>
#include <vector>

#include <sqlite3.h>

namespace dcp {
namespace {

constexpr int kSupportedSchemaVersion = 1;

constexpr const char* kResolveSql =
    "SELECT p.plugin_id "
    "FROM plugin_info AS p "
    "JOIN model_info AS m ON m.plugin_id = p.plugin_id "
    "WHERE p.type = 'model' "
    "AND p.enabled = 1 "
    "AND p.name = ? "
    "AND p.version = ? "
    "AND m.function_type = ? "
    "AND m.theory = ? "
    "AND m.institution = ? "
    "AND m.operating_system = ?;";

constexpr const char* kCandidateSql =
    "SELECT p.enabled, p.version, m.function_type, m.theory, m.institution, m.operating_system "
    "FROM plugin_info AS p "
    "JOIN model_info AS m ON m.plugin_id = p.plugin_id "
    "WHERE p.type = 'model' AND p.name = ? "
    "ORDER BY p.plugin_id;";

class DatabaseConnection
{
public:
    DatabaseConnection() = default;

    ~DatabaseConnection()
    {
        if (m_database != nullptr) {
            sqlite3_close(m_database);
        }
    }

    DatabaseConnection(const DatabaseConnection&) = delete;
    DatabaseConnection& operator=(const DatabaseConnection&) = delete;

    /**
     * @brief 只读打开插件数据库并启用外键约束
     * @param databasePath 数据库路径
     * @param errorMessage 失败时写入中文错误信息
     * @return 打开成功时返回 true
     */
    bool OpenReadonly(const std::string& databasePath, std::string& errorMessage)
    {
        const int openResult = sqlite3_open_v2(databasePath.c_str(), &m_database, SQLITE_OPEN_READONLY, nullptr);
        if (openResult != SQLITE_OK) {
            const std::string reason = m_database == nullptr ? "内存不足" : sqlite3_errmsg(m_database);
            errorMessage = "插件数据库不存在或无法只读打开: " + databasePath + " (" + reason + ")";
            return false;
        }

        const int pragmaResult = sqlite3_exec(m_database, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);
        if (pragmaResult != SQLITE_OK) {
            errorMessage = "插件数据库无法启用外键约束: " + std::string(sqlite3_errmsg(m_database));
            return false;
        }
        return true;
    }

    /** @brief 获取借用的 SQLite 连接。 */
    sqlite3* Get() const { return m_database; }

private:
    sqlite3* m_database = nullptr;
};

class Statement
{
public:
    Statement() = default;

    ~Statement()
    {
        if (m_statement != nullptr) {
            sqlite3_finalize(m_statement);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    /**
     * @brief 准备 SQLite 查询语句
     * @param database 数据库连接
     * @param sql SQL 文本
     * @param errorMessage 失败时写入中文错误信息
     * @return 准备成功时返回 true
     */
    bool Prepare(sqlite3* database, const char* sql, std::string& errorMessage)
    {
        const int prepareResult = sqlite3_prepare_v2(database, sql, -1, &m_statement, nullptr);
        if (prepareResult != SQLITE_OK) {
            errorMessage = "插件数据库语句准备失败: " + std::string(sqlite3_errmsg(database));
            return false;
        }
        return true;
    }

    /**
     * @brief 绑定一个文本查询参数
     * @param index 从 1 开始的参数序号
     * @param value 参数值
     * @param errorMessage 失败时写入中文错误信息
     * @return 绑定成功时返回 true
     */
    bool BindText(int index, const std::string& value, std::string& errorMessage)
    {
        const int bindResult = sqlite3_bind_text(m_statement, index, value.c_str(), -1, SQLITE_TRANSIENT);
        if (bindResult != SQLITE_OK) {
            errorMessage = "插件数据库参数绑定失败: " + std::string(sqlite3_errmsg(sqlite3_db_handle(m_statement)));
            return false;
        }
        return true;
    }

    /** @brief 获取借用的 SQLite 语句。 */
    sqlite3_stmt* Get() const { return m_statement; }

private:
    sqlite3_stmt* m_statement = nullptr;
};

struct BaselineCandidate
{
    bool isEnabled = false;
    std::string identityVersion;
    std::string functionType;
    std::string theory;
    std::string institution;
    std::string operatingSystem;
};

/**
 * @brief 去除身份字段首尾 ASCII 空白
 * @param value 原始字段值
 * @return 规范化后的字段值
 */
std::string NormalizeField(const std::string& value)
{
    const auto isSpace = [](char character) {
        return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f' ||
               character == '\v';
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

/**
 * @brief 规范化版本字段并移除前导 V/v
 * @param value 原始版本
 * @return 规范化后的版本
 */
std::string NormalizeVersion(const std::string& value)
{
    std::string normalized = NormalizeField(value);
    if (!normalized.empty() && (normalized.front() == 'V' || normalized.front() == 'v')) {
        normalized.erase(0, 1);
    }
    return normalized;
}

/**
 * @brief 统一规范化模型包的六个身份字段
 * @param packageInfo 原始模型包身份
 * @return 规范化后的模型包身份
 */
ModelPackageInfo NormalizePackageInfo(const ModelPackageInfo& packageInfo)
{
    ModelPackageInfo normalized;
    normalized.name = NormalizeField(packageInfo.name);
    normalized.identityVersion = NormalizeVersion(packageInfo.identityVersion);
    normalized.functionType = NormalizeField(packageInfo.functionType);
    normalized.theory = NormalizeField(packageInfo.theory);
    normalized.institution = NormalizeField(packageInfo.institution);
    normalized.operatingSystem = NormalizeField(packageInfo.operatingSystem);
    return normalized;
}

/**
 * @brief 读取 SQLite 文本列并将 NULL 转为空串
 * @param statement 当前结果行
 * @param columnIndex 从 0 开始的列序号
 * @return 列文本
 */
std::string ReadColumnText(sqlite3_stmt* statement, int columnIndex)
{
    const auto* text = sqlite3_column_text(statement, columnIndex);
    return text == nullptr ? "" : reinterpret_cast<const char*>(text);
}

/**
 * @brief 按固定顺序绑定模型包六字段
 * @param statement 查询语句
 * @param packageInfo 规范化模型包身份
 * @param errorMessage 失败时写入中文错误信息
 * @return 全部绑定成功时返回 true
 */
bool BindPackageInfo(Statement& statement, const ModelPackageInfo& packageInfo, std::string& errorMessage)
{
    return statement.BindText(1, packageInfo.name, errorMessage) &&
           statement.BindText(2, packageInfo.identityVersion, errorMessage) &&
           statement.BindText(3, packageInfo.functionType, errorMessage) &&
           statement.BindText(4, packageInfo.theory, errorMessage) &&
           statement.BindText(5, packageInfo.institution, errorMessage) &&
           statement.BindText(6, packageInfo.operatingSystem, errorMessage);
}

/**
 * @brief 当字段值不同时追加一条差异
 * @param differences 差异集合
 * @param fieldName 字段名
 * @param actualValue 模型包实际值
 * @param baselineValue 数据库基线值
 */
void AddDifference(std::vector<ModelFieldDifference>& differences, const std::string& fieldName,
                   const std::string& actualValue, const std::string& baselineValue)
{
    if (actualValue != baselineValue) {
        differences.push_back(ModelFieldDifference{fieldName, actualValue, baselineValue});
    }
}

/**
 * @brief 构造身份解析失败结果
 * @param status 失败状态
 * @param message 中文错误信息
 * @return 结构化失败结果
 */
ModelResolutionResult MakeFailure(ModelResolutionStatus status, std::string message)
{
    ModelResolutionResult result;
    result.status = status;
    result.message = std::move(message);
    return result;
}

/**
 * @brief 检查插件数据库版本和查询所需结构
 * @param database 数据库连接
 * @param databasePath 数据库路径
 * @param failure 失败时写入结构化结果
 * @return Schema 兼容时返回 true
 */
bool CheckSchema(sqlite3* database, const std::string& databasePath, ModelResolutionResult& failure)
{
    std::string statementError;
    Statement versionStatement;
    if (!versionStatement.Prepare(database, "PRAGMA user_version;", statementError)) {
        failure = MakeFailure(ModelResolutionStatus::kSchemaIncompatible,
                              "无法读取插件数据库 Schema 版本: " + databasePath + " (" + statementError + ")");
        return false;
    }

    const int versionStepResult = sqlite3_step(versionStatement.Get());
    if (versionStepResult != SQLITE_ROW) {
        failure =
            MakeFailure(ModelResolutionStatus::kSchemaIncompatible, "无法读取插件数据库 Schema 版本: " + databasePath);
        return false;
    }

    const int userVersion = sqlite3_column_int(versionStatement.Get(), 0);
    if (userVersion != kSupportedSchemaVersion) {
        failure = MakeFailure(ModelResolutionStatus::kSchemaIncompatible,
                              "插件数据库 Schema 版本不兼容: user_version=" + std::to_string(userVersion) + "，期望 " +
                                  std::to_string(kSupportedSchemaVersion));
        return false;
    }

    Statement schemaProbe;
    if (!schemaProbe.Prepare(database, kResolveSql, statementError)) {
        failure = MakeFailure(ModelResolutionStatus::kSchemaIncompatible,
                              "插件数据库 Schema 不兼容: " + databasePath + " (" + statementError + ")");
        return false;
    }
    return true;
}

/**
 * @brief 查询同名模型并生成禁用或字段差异诊断
 * @param database 数据库连接
 * @param packageInfo 规范化模型包身份
 * @return 结构化诊断结果
 */
ModelResolutionResult DiagnoseMismatch(sqlite3* database, const ModelPackageInfo& packageInfo)
{
    std::string statementError;
    Statement statement;
    if (!statement.Prepare(database, kCandidateSql, statementError)) {
        return MakeFailure(ModelResolutionStatus::kSchemaIncompatible, statementError);
    }
    if (!statement.BindText(1, packageInfo.name, statementError)) {
        return MakeFailure(ModelResolutionStatus::kQueryFailed, statementError);
    }

    std::vector<BaselineCandidate> candidates;
    int stepResult = SQLITE_OK;
    while ((stepResult = sqlite3_step(statement.Get())) == SQLITE_ROW) {
        BaselineCandidate candidate;
        candidate.isEnabled = sqlite3_column_int(statement.Get(), 0) == 1;
        candidate.identityVersion = ReadColumnText(statement.Get(), 1);
        candidate.functionType = ReadColumnText(statement.Get(), 2);
        candidate.theory = ReadColumnText(statement.Get(), 3);
        candidate.institution = ReadColumnText(statement.Get(), 4);
        candidate.operatingSystem = ReadColumnText(statement.Get(), 5);
        candidates.push_back(std::move(candidate));
    }
    if (stepResult != SQLITE_DONE) {
        return MakeFailure(ModelResolutionStatus::kQueryFailed,
                           "插件数据库诊断查询失败: " + std::string(sqlite3_errmsg(database)));
    }
    if (candidates.empty()) {
        return MakeFailure(ModelResolutionStatus::kNotRegistered, "模型名称未登记: name=" + packageInfo.name);
    }

    const BaselineCandidate* selectedCandidate = &candidates.front();
    for (const auto& candidate : candidates) {
        if (candidate.identityVersion == packageInfo.identityVersion) {
            selectedCandidate = &candidate;
            break;
        }
    }

    ModelResolutionResult result;
    AddDifference(result.differences, "identity_version", packageInfo.identityVersion,
                  selectedCandidate->identityVersion);
    AddDifference(result.differences, "function_type", packageInfo.functionType, selectedCandidate->functionType);
    AddDifference(result.differences, "theory", packageInfo.theory, selectedCandidate->theory);
    AddDifference(result.differences, "institution", packageInfo.institution, selectedCandidate->institution);
    AddDifference(result.differences, "operating_system", packageInfo.operatingSystem,
                  selectedCandidate->operatingSystem);

    if (!selectedCandidate->isEnabled) {
        result.status = ModelResolutionStatus::kDisabled;
        result.message =
            "模型已禁用: name=" + packageInfo.name + " identity_version=" + selectedCandidate->identityVersion;
        return result;
    }

    result.status = ModelResolutionStatus::kFieldMismatch;
    result.message = "模型身份字段与数据库基线不一致: name=" + packageInfo.name;
    return result;
}

}  // namespace

bool ModelResolutionResult::IsResolved() const
{
    return status == ModelResolutionStatus::kResolved && identity.has_value();
}

ModelRegistry::ModelRegistry(std::string databasePath) : m_databasePath(std::move(databasePath)) {}

ModelResolutionResult ModelRegistry::Resolve(const ModelPackageInfo& packageInfo) const
{
    const ModelPackageInfo normalizedPackageInfo = NormalizePackageInfo(packageInfo);

    DatabaseConnection databaseConnection;
    std::string databaseError;
    if (!databaseConnection.OpenReadonly(m_databasePath, databaseError)) {
        return MakeFailure(ModelResolutionStatus::kDatabaseUnavailable, std::move(databaseError));
    }

    ModelResolutionResult schemaFailure;
    if (!CheckSchema(databaseConnection.Get(), m_databasePath, schemaFailure)) {
        return schemaFailure;
    }

    std::string statementError;
    Statement statement;
    if (!statement.Prepare(databaseConnection.Get(), kResolveSql, statementError)) {
        return MakeFailure(ModelResolutionStatus::kSchemaIncompatible, std::move(statementError));
    }
    if (!BindPackageInfo(statement, normalizedPackageInfo, statementError)) {
        return MakeFailure(ModelResolutionStatus::kQueryFailed, std::move(statementError));
    }

    const int firstStepResult = sqlite3_step(statement.Get());
    if (firstStepResult == SQLITE_DONE) {
        return DiagnoseMismatch(databaseConnection.Get(), normalizedPackageInfo);
    }
    if (firstStepResult != SQLITE_ROW) {
        return MakeFailure(ModelResolutionStatus::kQueryFailed,
                           "插件数据库身份查询失败: " + std::string(sqlite3_errmsg(databaseConnection.Get())));
    }

    const std::int64_t pluginId = sqlite3_column_int64(statement.Get(), 0);
    const int finalStepResult = sqlite3_step(statement.Get());
    if (finalStepResult == SQLITE_ROW) {
        return MakeFailure(ModelResolutionStatus::kQueryFailed, "插件数据库返回了重复的模型身份记录");
    }
    if (finalStepResult != SQLITE_DONE) {
        return MakeFailure(ModelResolutionStatus::kQueryFailed,
                           "插件数据库身份查询失败: " + std::string(sqlite3_errmsg(databaseConnection.Get())));
    }
    if (pluginId <= 0) {
        return MakeFailure(ModelResolutionStatus::kInvalidPluginId,
                           "解析到的 plugin_id 非法（必须大于 0）: " + std::to_string(pluginId));
    }

    ModelResolutionResult result;
    result.status = ModelResolutionStatus::kResolved;
    result.identity = ModelIdentity{pluginId};
    return result;
}

}  // namespace dcp
