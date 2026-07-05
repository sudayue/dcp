/**
 * @file PluginUtils.cpp
 * @brief 插件运行时工具 — ZIP 解压
 *
 * 框架侧仅解压 ZIP 插件包，不解析 model_info.json、不生成 plugin.yaml、不算 plugin_id/catalog。
 */

#include "PluginUtils.h"
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace fs = std::filesystem;

namespace dcp {

namespace {

struct CommandOutput
{
    bool started = false;
    int exitCode = 0;
    std::string text;
};

/// 转义 shell 参数（单引号包裹，防止命令注入）
std::string ShellEscape(const std::string& s)
{
    std::string r = "'";
    r.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\'') {
            r += "'\\''";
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
    std::string direct = dir + "/model_info.json";
    std::ifstream f(direct);
    if (f.good()) {
        return direct;
    }

    std::string cmd = "find " + ShellEscape(dir) + " -maxdepth 2 -name model_info.json -print -quit 2>/dev/null";
    return TrimLineEnd(RunCommandAndReadOutput(cmd).text);
}

}  // namespace

PluginExtractResult ExtractAndPreparePlugin(const std::string& zipPath)
{
    PluginExtractResult result;

    std::error_code ec;
    std::string resolvedPluginDir = fs::exists(kPluginDir, ec)
                                        ? fs::canonical(kPluginDir, ec).string()
                                        : fs::absolute(kPluginDir).string();

    // 1. 验证 zip
    if (!std::ifstream(zipPath).good()) {
        result.error = "zip file not found: " + zipPath;
        return result;
    }

    // 2. 确定解压目标目录：有顶层目录 → 解到 pluginDir（zip 内 top dir 自然成子目录）；
    //    平铺结构 → 解到 pluginDir/<zip 文件名 stem>。
    std::string zipTopDir = DetectZipTopDir(zipPath);
    std::string destDir = zipTopDir.empty()
                              ? resolvedPluginDir + "/" + fs::path(zipPath).stem().string()
                              : resolvedPluginDir;
    INFOLOG("Plugin zip %s, extracting to %s",
            zipTopDir.empty() ? "is flat" : ("has top dir '" + zipTopDir + "'").c_str(),
            destDir.c_str());
    fs::create_directories(destDir, ec);
    if (ec) {
        result.error = "mkdir failed: " + destDir;
        return result;
    }

    // 3. 解压
    {
        std::string unzipErr;
        if (!UnzipToDir(zipPath, destDir, &unzipErr)) {
            result.error = unzipErr;
            return result;
        }
    }

    // 4. 定位 model_info.json + pluginBaseDir（确认是合法 ZIP 插件包）
    std::string jsonPath =
        zipTopDir.empty() ? destDir + "/model_info.json" : destDir + "/" + zipTopDir + "/model_info.json";
    if (!std::ifstream(jsonPath).good())
        jsonPath = FindModelJson(destDir);  // 回退扫描
    if (jsonPath.empty()) {
        result.error = "model_info.json not found after extraction";
        return result;
    }
    std::string pluginBaseDir = jsonPath.substr(0, jsonPath.rfind('/'));

    result.ok = true;
    result.extractedDir = pluginBaseDir;
    INFOLOG("Plugin extracted: zip=%s dir=%s", zipPath.c_str(), pluginBaseDir.c_str());
    return result;
}

std::vector<std::string> ExtractPluginZipsFromDirectory(std::vector<std::string>* errors)
{
    std::vector<std::string> extracted;

    std::error_code ec;
    if (!fs::exists(kPluginZipDir, ec) || !fs::is_directory(kPluginZipDir, ec)) {
        return extracted;  // zipDir 不存在，静默跳过
    }

    std::string resolvedPluginDir = fs::exists(kPluginDir, ec)
                                        ? fs::canonical(kPluginDir, ec).string()
                                        : fs::absolute(kPluginDir).string();

    for (const auto& entry : fs::directory_iterator(kPluginZipDir, ec)) {
        if (ec) {
            if (errors)
                errors->push_back("directory_iterator failed: " + ec.message());
            break;
        }
        if (!fs::is_regular_file(entry.path(), ec))
            continue;
        if (ec) { ec.clear(); continue; }
        ec.clear();

        std::string zipPath = entry.path().string();
        std::string ext = entry.path().extension().string();
        for (auto& c : ext)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".zip")
            continue;

        INFOLOG("Scanning plugin zip: %s", zipPath.c_str());

        // 推算解压后 pluginBaseDir：有顶层目录 → pluginDir/zipTopDir；平铺 → pluginDir/zipStem
        std::string zipTopDir = DetectZipTopDir(zipPath);
        std::string pluginBaseDir = zipTopDir.empty()
                                        ? resolvedPluginDir + "/" + entry.path().stem().string()
                                        : resolvedPluginDir + "/" + zipTopDir;

        // 已解压过（model_info.json 存在）→ 跳过（幂等）
        if (fs::exists(pluginBaseDir + "/model_info.json", ec)) {
            INFOLOG("Plugin zip already extracted, skipping: %s (target=%s)",
                    zipPath.c_str(), pluginBaseDir.c_str());
            extracted.push_back(pluginBaseDir);
            continue;
        }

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

}  // namespace dcp
