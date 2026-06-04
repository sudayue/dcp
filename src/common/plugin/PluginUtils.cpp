/**
 * @file PluginUtils.cpp
 * @brief 插件运行时工具 — zip 解压、plugin.yaml 自动生成
 */

#include "PluginUtils.h"

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {


namespace {

struct CommandOutput
{
    bool started = false;
    int exitCode = 0;
    std::string text;
};

/// 转义 shell 参数（单引号包裹，防止命令注入）
/// 示例: /path/to/file → '/path/to/file'
///       /path/with'quote → '/path/with'\''quote'
std::string ShellEscape(const std::string& s)
{
    std::string r = "'";
    r.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\'') {
            r += "'\\''";  // 结束引用 + 转义单引号 + 重新引用
        } else {
            r += c;
        }
    }
    r += '\'';
    return r;
}

std::string TrimLineEnd(std::string value)
{
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
        value.pop_back();
    }
    return value;
}

CommandOutput RunCommandAndReadOutput(const std::string& command)
{
    CommandOutput output;
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) {
        return output;
    }

    output.started = true;
    char buffer[4096];
    while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        output.text += buffer;
    }
    output.exitCode = pclose(pipe);
    return output;
}

/// 从 zip 中读取 model_info.json 内容（通过 unzip -p）
std::string ReadModelJsonFromZip(const std::string& zipPath)
{
    std::string cmd = "unzip -p " + ShellEscape(zipPath) + " '*/model_info.json' 'model_info.json' 2>/dev/null";
    return RunCommandAndReadOutput(cmd).text;
}

/// 检测 zip 是否有顶层目录（直接查询 model_info.json 在 zip 中的路径）
/// 如 model_info.json 在 Ram_linux_lib_ZHC/model_info.json → 返回 "Ram_linux_lib_ZHC"
/// 如 model_info.json 在根目录 → 返回空字符串（平铺结构）
std::string DetectZipTopDir(const std::string& zipPath)
{
    std::string cmd = "unzip -Z1 " + ShellEscape(zipPath) + " 2>/dev/null | grep model_info.json | head -1";
    std::string line = TrimLineEnd(RunCommandAndReadOutput(cmd).text);
    auto slash = line.find('/');
    if (slash != std::string::npos) {
        return line.substr(0, slash);
    }
    return {};
}

/// 解压整个 zip 到指定目录
bool UnzipToDir(const std::string& zipPath, const std::string& destDir, std::string* error)
{
    std::string cmd = "unzip -o " + ShellEscape(zipPath) + " -d " + ShellEscape(destDir) + " 2>&1";
    CommandOutput output = RunCommandAndReadOutput(cmd);
    if (!output.started) {
        *error = "failed to execute unzip";
        return false;
    }
    if (output.exitCode != 0) {
        *error = "unzip returned " + std::to_string(output.exitCode) + ": " + output.text;
        return false;
    }
    return true;
}

/// 在目录中递归查找 model_info.json（处理 zip 内顶层目录嵌套）
std::string FindModelJson(const std::string& dir)
{
    // 尝试直接路径
    std::string direct = dir + "/model_info.json";
    std::ifstream f(direct);
    if (f.good()) {
        return direct;
    }

    // 尝试一级子目录（如 Ram_linux_lib_ZHC/model_info.json）
    std::string cmd = "find " + ShellEscape(dir) + " -maxdepth 2 -name model_info.json -print -quit 2>/dev/null";
    return TrimLineEnd(RunCommandAndReadOutput(cmd).text);
}

}  // namespace

PluginExtractResult ExtractAndPreparePlugin(const std::string& zipPath)
{
    PluginExtractResult result;

    // 解析绝对路径（安装结构固定，常量定义见 PluginConstants.h）
    std::error_code ec;
    std::string resolvedGenericSo = std::filesystem::exists(kGenericPluginSoPath, ec)
                                        ? std::filesystem::canonical(kGenericPluginSoPath, ec).string()
                                        : kGenericPluginSoPath;
    std::string resolvedPluginDir = std::filesystem::exists(kPluginDir, ec)
                                        ? std::filesystem::canonical(kPluginDir, ec).string()
                                        : std::filesystem::absolute(kPluginDir).string();

    // 1. 验证 zip
    if (!std::ifstream(zipPath).good()) {
        result.error = "zip file not found: " + zipPath;
        return result;
    }

    // 2. 读取 model_info.json
    std::string jsonStr = ReadModelJsonFromZip(zipPath);
    if (jsonStr.empty()) {
        result.error = "model_info.json not found in zip: " + zipPath;
        return result;
    }

    // 3. 解析全部字段
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(jsonStr);
    } catch (const std::exception& e) {
        result.error = std::string("invalid model_info.json: ") + e.what();
        return result;
    }
    std::string pluginName = j.value("name", "");
    if (pluginName.empty()) {
        result.error = "model_info.json missing 'name' field";
        return result;
    }
    std::string pluginId = DerivePluginId(pluginName);

    std::string version = j.value("version", "1.0");
    if (!version.empty() && (version[0] == 'V' || version[0] == 'v'))
        version = version.substr(1);

    std::string institution = j.value("institution", pluginName);
    std::vector<std::string> algorithms;
    if (j.contains("function") && j["function"].is_array()) {
        for (const auto& func : j["function"])
            algorithms.push_back(DeriveAlgorithmFromFunction(func.get<std::string>(), pluginId));
    }
    if (algorithms.empty())
        algorithms.push_back(pluginId);

    // 4. 确定解压目标目录
    std::string zipTopDir = DetectZipTopDir(zipPath);
    std::string destDir = zipTopDir.empty() ? resolvedPluginDir + "/" + pluginId : resolvedPluginDir;
    INFOLOG("Plugin zip %s, extracting to %s",
            zipTopDir.empty() ? "is flat" : ("has top dir '" + zipTopDir + "'").c_str(), destDir.c_str());
    std::filesystem::create_directories(destDir, ec);
    if (ec) {
        result.error = "mkdir failed: " + destDir;
        return result;
    }
    {
        std::string unzipErr;
        if (!UnzipToDir(zipPath, destDir, &unzipErr)) {
            result.error = unzipErr;
            return result;
        }
    }

    // 5. 定位 model_info.json + pluginBaseDir
    std::string jsonPath =
        zipTopDir.empty() ? destDir + "/model_info.json" : destDir + "/" + zipTopDir + "/model_info.json";
    if (!std::ifstream(jsonPath).good())
        jsonPath = FindModelJson(destDir);  // 回退扫描
    if (jsonPath.empty()) {
        result.error = "model_info.json not found after extraction";
        return result;
    }
    std::string pluginBaseDir = jsonPath.substr(0, jsonPath.rfind('/'));

    // 6. 生成 plugin.yaml（仅必要字段）
    std::ofstream yaml(pluginBaseDir + "/plugin.yaml");
    if (!yaml.good()) {
        result.error = "failed to write plugin.yaml";
        return result;
    }
    yaml << "# Auto-generated by ExtractAndPreparePlugin\n"
         << "plugin_id: " << pluginId << "\n"
         << "plugin_version: \"" << version << "\"\n"
         << "protocol_version: " << kPluginProtocolVersion << "\n"
         << "display_name: " << institution << "\n"
         << "library: " << resolvedGenericSo << "\n"
         << "algorithms:\n";
    for (const auto& algo : algorithms)
        yaml << "  - " << algo << "\n";
    yaml << "default_timeout_ms: " << kDefaultPluginTimeoutMs << "\n";

    // 7. 生成 plugin_info.txt
    std::ofstream info(pluginBaseDir + "/plugin_info.txt");
    if (info.good()) {
        info << "plugin_id=" << pluginId << "\nalgorithms=";
        for (size_t i = 0; i < algorithms.size(); ++i)
            info << (i > 0 ? "," : "") << algorithms[i];
        info << "\n";
    }

    result.ok = true;
    result.extractedDir = pluginBaseDir;
    INFOLOG("Plugin extracted: zip=%s plugin=%s dir=%s algorithms=%zu", zipPath.c_str(), pluginId.c_str(),
            pluginBaseDir.c_str(), algorithms.size());
    return result;
}

std::vector<std::string> ExtractPluginZipsFromDirectory(std::vector<std::string>* errors)
{
    std::vector<std::string> extracted;

    // 所有路径常量定义见 PluginConstants.h
    std::error_code ec;
    if (!std::filesystem::exists(kPluginZipDir, ec) || !std::filesystem::is_directory(kPluginZipDir, ec)) {
        return extracted;  // zipDir 不存在，静默跳过
    }

    // 解析 pluginDir 为绝对路径（用于计算目标路径）
    std::string resolvedPluginDir = std::filesystem::exists(kPluginDir, ec)
                                        ? std::filesystem::canonical(kPluginDir, ec).string()
                                        : std::filesystem::absolute(kPluginDir).string();

    for (const auto& entry : std::filesystem::directory_iterator(kPluginZipDir, ec)) {
        if (ec) {
            if (errors)
                errors->push_back("directory_iterator failed: " + ec.message());
            break;
        }
        if (!entry.is_regular_file(ec))
            continue;
        ec.clear();  // 重置 ec，避免污染后续 directory_iterator 迭代

        std::string zipPath = entry.path().string();
        // 检查扩展名 .zip（大小写不敏感）
        std::string ext = entry.path().extension().string();
        for (auto& c : ext)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".zip")
            continue;

        INFOLOG("Scanning plugin zip: %s", zipPath.c_str());

        // 读取 model_info.json 推导 pluginId 和顶层目录
        std::string jsonStr = ReadModelJsonFromZip(zipPath);
        std::string pluginId;
        std::string zipTopDir;
        if (!jsonStr.empty()) {
            try {
                nlohmann::json j = nlohmann::json::parse(jsonStr);
                std::string name = j.value("name", "");
                if (!name.empty()) {
                    pluginId = DerivePluginId(name);
                }
            } catch (const std::exception& e) {
                WARNLOG("PluginUtils: failed to parse model_info.json from zip %s: %s", zipPath.c_str(), e.what());
            }
            zipTopDir = DetectZipTopDir(zipPath);
        }

        // 推算解压目标目录
        std::string targetDir;
        if (!zipTopDir.empty()) {
            targetDir = resolvedPluginDir + "/" + zipTopDir;
        } else if (!pluginId.empty()) {
            targetDir = resolvedPluginDir + "/" + pluginId;
        } else {
            // 兜底：使用 zip 文件名（去扩展名）
            targetDir = resolvedPluginDir + "/" + entry.path().stem().string();
        }

        // 已解压过 → 跳过（幂等）
        if (std::filesystem::exists(targetDir + "/plugin.yaml", ec)) {
            INFOLOG("Plugin zip already extracted, skipping: %s (target=%s)", zipPath.c_str(), targetDir.c_str());
            extracted.push_back(targetDir);  // 仍视为已就绪
            continue;
        }

        // 执行解压
        PluginExtractResult result = ExtractAndPreparePlugin(zipPath);
        if (!result.ok) {
            WARNLOG("Failed to extract plugin zip: %s, error=%s", zipPath.c_str(), result.error.c_str());
            if (errors)
                errors->push_back(zipPath + ": " + result.error);
            continue;
        }

        INFOLOG("Plugin zip extracted successfully: %s -> %s", zipPath.c_str(), result.extractedDir.c_str());
        extracted.push_back(result.extractedDir);
    }

    return extracted;
}

std::vector<std::string> ExtractPluginZipsForStartup(const std::string& logPrefix)
{
    std::vector<std::string> zipErrors;
    auto extracted = ExtractPluginZipsFromDirectory(&zipErrors);
    for (const auto& error : zipErrors) {
        WARNLOG("%s: plugin zip extraction failed: %s", logPrefix.c_str(), error.c_str());
    }
    if (!extracted.empty()) {
        INFOLOG("%s: extracted %zu plugin zip(s) to %s", logPrefix.c_str(), extracted.size(), kPluginDir);
    }
    return extracted;
}

std::string ComputeModelId(const std::string& jsonStr)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(jsonStr.data()), jsonStr.size(), hash);

    char modelId[32];
    for (int i = 0; i < 6; ++i) {  // 前 12 hex 位（6 字节）
        snprintf(modelId + i * 2, 3, "%02x", hash[i]);
    }
    modelId[12] = '\0';
    return modelId;
}

bool ScanPluginZipsMetadata(std::vector<PluginZipMeta>* results)
{
    if (!results) return false;

    std::error_code ec;
    if (!std::filesystem::exists(kPluginZipDir, ec) || !std::filesystem::is_directory(kPluginZipDir, ec)) {
        return true;  // 目录不存在，静默成功
    }

    for (const auto& entry : std::filesystem::directory_iterator(kPluginZipDir, ec)) {
        if (ec) break;

        if (!entry.is_regular_file(ec)) continue;
        ec.clear();

        std::string ext = entry.path().extension().string();
        for (auto& c : ext)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".zip") continue;

        std::string zipPath = entry.path().string();
        std::string jsonStr = ReadModelJsonFromZip(zipPath);
        if (jsonStr.empty()) {
            DBGLOG("PluginUtils: no model_info.json in zip %s, skipping", zipPath.c_str());
            continue;
        }

        PluginZipMeta meta;
        meta.zipFile = entry.path().filename().string();
        meta.modelInfoJson = jsonStr;
        meta.modelId = ComputeModelId(jsonStr);

        // 推导 pluginId
        try {
            nlohmann::json j = nlohmann::json::parse(jsonStr);
            std::string name = j.value("name", "");
            meta.pluginId = name.empty() ? "unknown" : DerivePluginId(name);
        } catch (const std::exception& e) {
            WARNLOG("PluginUtils: failed to parse model_info.json from %s: %s", zipPath.c_str(), e.what());
            meta.pluginId = "unknown";
        }

        INFOLOG("PluginUtils: scanned zip=%s model_id=%s plugin_id=%s",
                meta.zipFile.c_str(), meta.modelId.c_str(), meta.pluginId.c_str());
        results->push_back(std::move(meta));
    }

    return true;
}

}  // namespace dcp
