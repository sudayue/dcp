/**
 * @file ModelPackageParser.cpp
 * @brief 模型包元数据解析实现
 */

#include "ModelPackageParser.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

namespace dcp {
namespace {

namespace fs = std::filesystem;

constexpr int kMetadataDigestBytes = 16;

/**
 * @brief 读取完整二进制文件内容
 * @param path 文件路径
 * @param content 输出文件内容
 * @param error 失败时写入中文错误信息
 * @return 读取成功时返回 true
 */
bool ReadFileContent(const fs::path& path, std::string& content, std::string& error)
{
    std::ifstream fileStream(path, std::ios::ate | std::ios::binary);
    if (!fileStream.is_open()) {
        error = "无法打开文件: " + path.string();
        return false;
    }
    const std::ifstream::pos_type fileSize = fileStream.tellg();
    if (fileSize < 0) {
        error = "无法读取文件长度: " + path.string();
        return false;
    }
    content.resize(static_cast<size_t>(fileSize));
    fileStream.seekg(0);
    fileStream.read(content.data(), static_cast<std::streamsize>(content.size()));
    if (!fileStream && !content.empty()) {
        error = "读取文件内容失败: " + path.string();
        return false;
    }
    return true;
}

/**
 * @brief 提取模型字段的原始字符串
 * @param modelJson 模型元数据对象
 * @param key 字段名
 * @return 字符串原值；数组中的首个字符串；其他类型返回空串
 */
std::string ExtractRawField(const nlohmann::json& modelJson, const char* key)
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
 * @brief 将模型展示名规范化为小写下划线形式
 * @param name 原始模型名
 * @return 规范化后的展示名
 */
std::string NormalizeModelName(const std::string& name)
{
    std::string expanded;
    expanded.reserve(name.size());
    for (char character : name) {
        if (std::isalnum(static_cast<unsigned char>(character))) {
            expanded.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        } else {
            expanded.push_back('_');
        }
    }

    std::string result;
    result.reserve(expanded.size());
    bool previousWasUnderscore = true;
    for (char character : expanded) {
        if (character == '_') {
            if (!previousWasUnderscore) {
                result.push_back('_');
                previousWasUnderscore = true;
            }
        } else {
            result.push_back(character);
            previousWasUnderscore = false;
        }
    }
    return result;
}

/**
 * @brief 计算规范化模型元数据的截断 SHA256 摘要
 * @param normalizedJson 规范化 JSON
 * @return 32 位小写十六进制摘要
 */
std::string ComputeMetadataDigest(const std::string& normalizedJson)
{
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    SHA256(reinterpret_cast<const unsigned char*>(normalizedJson.data()), normalizedJson.size(), hash.data());

    std::string digestHex;
    digestHex.reserve(kMetadataDigestBytes * 2);
    std::array<char, 3> hexByteBuffer{};
    for (int i = 0; i < kMetadataDigestBytes; ++i) {
        std::snprintf(hexByteBuffer.data(), hexByteBuffer.size(), "%02x", hash[static_cast<size_t>(i)]);
        digestHex.append(hexByteBuffer.data(), 2);
    }
    return digestHex;
}

/**
 * @brief 从 JSON 对象填充模型包描述
 * @param modelJson 模型元数据对象
 * @param normalizedJson 规范化后的完整 JSON
 * @param descriptor 输出模型包描述
 * @param error 失败时写入中文错误信息
 * @return 字段合法时返回 true
 */
bool ParseDescriptor(const nlohmann::json& modelJson, const std::string& normalizedJson,
                     ModelPackageDescriptor& descriptor, std::string& error)
{
    const std::string name = modelJson.value("name", "");
    if (name.empty()) {
        error = "model_info.json 缺少 name 字段";
        return false;
    }
    descriptor.modelName = NormalizeModelName(name);
    if (descriptor.modelName.empty()) {
        error = "model_info.json 的 name 规范化后为空";
        return false;
    }

    descriptor.runtimeVersion = modelJson.value("version", "1.0");
    if (!descriptor.runtimeVersion.empty() &&
        (descriptor.runtimeVersion.front() == 'V' || descriptor.runtimeVersion.front() == 'v')) {
        descriptor.runtimeVersion.erase(0, 1);
    }

    descriptor.packageInfo.name = name;
    descriptor.packageInfo.identityVersion = ExtractRawField(modelJson, "model_version");
    if (descriptor.packageInfo.identityVersion.empty()) {
        descriptor.packageInfo.identityVersion = ExtractRawField(modelJson, "version");
    }
    descriptor.packageInfo.functionType = ExtractRawField(modelJson, "function_type");
    descriptor.packageInfo.theory = ExtractRawField(modelJson, "theory");
    descriptor.packageInfo.institution = ExtractRawField(modelJson, "institution");
    descriptor.packageInfo.operatingSystem = ExtractRawField(modelJson, "operating_system");

    if (modelJson.contains("function") && modelJson["function"].is_array()) {
        for (const auto& functionEntry : modelJson["function"]) {
            if (functionEntry.is_string()) {
                descriptor.algorithms.push_back(functionEntry.get<std::string>());
            }
        }
    }
    if (descriptor.algorithms.empty()) {
        descriptor.algorithms.push_back(name);
    }
    std::sort(descriptor.algorithms.begin(), descriptor.algorithms.end());
    descriptor.algorithms.erase(std::unique(descriptor.algorithms.begin(), descriptor.algorithms.end()),
                                descriptor.algorithms.end());

    descriptor.libraryName = modelJson.value("dynamic_link_lib_name", "");
    if (descriptor.libraryName.empty()) {
        error = "dynamic_link_lib_name 不能为空";
        return false;
    }
    descriptor.calculationFunctionName = modelJson.value("calc_function_name", "");
    if (descriptor.calculationFunctionName.empty()) {
        error = "calc_function_name 不能为空";
        return false;
    }
    if (!modelJson.value("ld_library_path", "").empty()) {
        error = "不支持运行期 ld_library_path，请为算法库配置基于 $ORIGIN 的 RUNPATH";
        return false;
    }

    descriptor.calculationFunctionSignature = modelJson.value("calc_func_signature", "string_ref");
    if (descriptor.calculationFunctionSignature != "string_ref" && descriptor.calculationFunctionSignature != "cstr" &&
        descriptor.calculationFunctionSignature != "dcp_model_api_v1") {
        error = "不支持的 calc_func_signature: " + descriptor.calculationFunctionSignature;
        return false;
    }

    const auto readPositiveSize = [&modelJson, &error](const char* key, size_t defaultValue) {
        const auto value = modelJson.value<std::int64_t>(key, static_cast<std::int64_t>(defaultValue));
        if (value <= 0) {
            error = std::string(key) + " 必须大于 0";
            return size_t{0};
        }
        return static_cast<size_t>(value);
    };
    descriptor.maxPayloadBytes = readPositiveSize("max_payload_bytes", descriptor.maxPayloadBytes);
    descriptor.maxResultBytes = readPositiveSize("max_result_bytes", descriptor.maxResultBytes);
    descriptor.maxConcurrency = readPositiveSize("max_concurrency", descriptor.maxConcurrency);
    descriptor.maxQueueDepth = readPositiveSize("max_queue_depth", descriptor.maxQueueDepth);
    if (!error.empty()) {
        return false;
    }

    descriptor.modelInfoJson = normalizedJson;
    descriptor.metadataDigest = ComputeMetadataDigest(normalizedJson);
    return true;
}

}  // namespace

ModelPackageParseResult ModelPackageParser::Parse(std::string_view modelDirectory)
{
    const fs::path jsonPath = fs::path(modelDirectory) / "model_info.json";
    std::string rawContent;
    std::string error;
    if (!ReadFileContent(jsonPath, rawContent, error)) {
        return {std::nullopt, std::move(error)};
    }

    try {
        const nlohmann::json modelJson = nlohmann::json::parse(rawContent);
        ModelPackageDescriptor descriptor;
        if (!ParseDescriptor(modelJson, modelJson.dump(), descriptor, error)) {
            return {std::nullopt, std::move(error)};
        }
        return {std::move(descriptor), ""};
    } catch (const nlohmann::json::parse_error& parseError) {
        return {std::nullopt, "model_info.json 格式无效: path=" + jsonPath.string() + " error=" + parseError.what()};
    } catch (const nlohmann::json::exception& fieldError) {
        return {std::nullopt, "模型信息字段类型无效: " + std::string(fieldError.what())};
    } catch (const std::exception& unexpectedError) {
        return {std::nullopt, "模型信息解析异常: " + std::string(unexpectedError.what())};
    }
}

}  // namespace dcp
