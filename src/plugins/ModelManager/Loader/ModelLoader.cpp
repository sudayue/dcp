/**
 * @file ModelLoader.cpp
 * @brief 零框架依赖的模型加载器实现
 */

#include "ModelLoader.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#ifdef __linux__
#include <elf.h>
#endif

#include "Log/Log.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

// ===== 常量 =====

/// pluginId 取 SHA256 前 N 字节（2N hex 字符）。16 字节 = 128 bit，碰撞面足够。
constexpr int kPluginIdHashBytes = 16;

// ===== model_info.json 解析 =====

struct ParsedModelInfo {
    std::string pluginVersion;
    std::string libraryName;
    std::string calcFunctionName;
    bool isCstr = false;
    std::string envScript;
    std::vector<std::string> algorithms;

    bool Parse(const nlohmann::json& modelJson, std::string& error)
    {
        if (modelJson.value("name", "") == "") {
            error = "model_info.json missing 'name' field";
            return false;
        }

        std::string version = modelJson.value("version", "1.0");
        if (!version.empty() && (version[0] == 'V' || version[0] == 'v'))
            version = version.substr(1);
        pluginVersion = version;

        // function[] 原样作为算法名；缺失/空则回退 [name]。
        // 算法名仅作插件侧"是否在册"校验，不参与 Master/Worker 路由（路由按 plugin_id），
        // 故无需构造可读/带命名空间的名称。
        if (modelJson.contains("function") && modelJson["function"].is_array()) {
            for (const auto& func : modelJson["function"]) {
                if (func.is_string()) algorithms.push_back(func.get<std::string>());
            }
        }
        if (algorithms.empty()) {
            algorithms.push_back(modelJson.value("name", ""));
        }
        std::sort(algorithms.begin(), algorithms.end());
        algorithms.erase(std::unique(algorithms.begin(), algorithms.end()), algorithms.end());

        libraryName = modelJson.value("dynamic_link_lib_name", "");
        calcFunctionName = modelJson.value("calc_function_name", "");
        envScript = modelJson.value("env_script", "");

        std::string signatureStr = modelJson.value("calc_func_signature", "string_ref");
        isCstr = (signatureStr == "cstr");
        INFOLOG("[ModelLoader] calc_func_signature: raw='%s' -> %s",
                signatureStr.c_str(), isCstr ? "cstr" : "string_ref");

        return true;
    }
};

// ===== 文件读取 =====

bool ReadFileContent(const fs::path& path, std::string& content, std::string& error)
{
    std::ifstream fileStream(path, std::ios::ate | std::ios::binary);
    if (!fileStream.is_open()) {
        error = "failed to open: " + path.string();
        return false;
    }
    std::ifstream::pos_type pos = fileStream.tellg();
    if (pos < 0) {
        error = "tellg failed: " + path.string();
        return false;
    }
    content.resize(static_cast<size_t>(pos));
    fileStream.seekg(0);
    fileStream.read(&content[0], static_cast<std::streamsize>(content.size()));
    return true;
}

// ===== pluginId（SHA256 前 16 字节） =====

std::string ComputeModelId(const std::string& normalizedJson)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(normalizedJson.data()),
           normalizedJson.size(), hash);

    std::string hex;
    hex.reserve(kPluginIdHashBytes * 2);
    char buf[3];
    for (int i = 0; i < kPluginIdHashBytes; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", hash[i]);
        hex.append(buf, 2);
    }
    return hex;
}

// ===== catalog 解析与匹配 =====

struct BenchmarkModel {
    int id = -1;
    std::unordered_map<std::string, std::string> fields;
};

struct BenchmarkCatalog {
    std::string sourceFile;
    std::vector<BenchmarkModel> models;
};

/// 提取 json 值的可比较字符串：数组取首元素 dump，标量直接 dump
std::string ExtractFieldValue(const nlohmann::json& value)
{
    if (value.is_array() && !value.empty()) {
        return value[0].dump();
    }
    return value.dump();
}

/// 从 modelJson 取字段值；model_version 缺失时回退到 version（与旧版契约一致）
std::string ExtractModelField(const nlohmann::json& modelJson, const std::string& key)
{
    if (modelJson.contains(key)) {
        return ExtractFieldValue(modelJson[key]);
    }
    if (key == "model_version" && modelJson.contains("version")) {
        return ExtractFieldValue(modelJson["version"]);
    }
    return std::string();
}

bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog& catalog)
{
    std::ifstream fileStream(jsonPath);
    if (!fileStream.is_open()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json catalogJson;
    try {
        catalogJson = nlohmann::json::parse(fileStream);
    } catch (const std::exception& e) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: invalid JSON in %s: %s",
               jsonPath.c_str(), e.what());
        return false;
    }

    catalog.sourceFile = jsonPath.substr(jsonPath.rfind('/') + 1);

    if (!catalogJson.contains("models") || !catalogJson["models"].is_array()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
        return false;
    }

    for (const auto& modelEntry : catalogJson["models"]) {
        BenchmarkModel model;
        std::string idStr = modelEntry.value("id", "");
        try {
            model.id = std::stoi(idStr);
        } catch (const std::exception&) {
            model.id = -1;
        }

        for (auto fieldIter = modelEntry.begin(); fieldIter != modelEntry.end(); ++fieldIter) {
            if (fieldIter.key() == "id") continue;
            model.fields[fieldIter.key()] = ExtractFieldValue(fieldIter.value());
        }
        catalog.models.push_back(std::move(model));
    }

    if (catalog.models.empty()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: empty models in %s", jsonPath.c_str());
        return false;
    }
    INFOLOG("[ModelLoader] BenchmarkCatalog: loaded %s - %zu models",
            catalog.sourceFile.c_str(), catalog.models.size());
    return true;
}

int MatchSingleModel(const BenchmarkCatalog& catalog, const nlohmann::json& modelJson)
{
    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty()) continue;
        bool matchFailed = false;
        for (const auto& field : model.fields) {
            if (ExtractModelField(modelJson, field.first) != field.second) {
                matchFailed = true;
                break;
            }
        }
        if (!matchFailed) {
            INFOLOG("[ModelLoader] BenchmarkCatalog: matched -> catalog id=%d (catalog=%s)",
                    model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

// ===== 环境注入 =====

/// 将字符串用单引号包裹，内部 ' 转义为 '\''，防 shell 注入
std::string ShellQuote(const std::string& s)
{
    std::string quoted = "'";
    for (char ch : s) {
        if (ch == '\'') {
            quoted += "'\\''";
        } else {
            quoted += ch;
        }
    }
    quoted += "'";
    return quoted;
}

/// source 指定脚本并将其导出的环境变量注入当前进程。
///
/// 约束：仅限加载阶段（brpc 线程启动前）调用。glibc setenv 非线程安全且全局
/// 修改 environ，本加载器在 Load() 内、服务启动前完成调用，属设计内行为。
void SourceEnvScript(const std::string& scriptPath)
{
    // 脚本路径作为 bash 位置参数 $1 传入（不拼进命令串），并用单引号转义，
    // 双重防止路径内 ' / ; / $() 等字符造成命令注入。
    std::string cmd = "bash -c 'source \"$1\" >/dev/null 2>&1; env -0' bash " + ShellQuote(scriptPath);
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) {
        WARNLOG("[ModelLoader] env script popen failed: %s", scriptPath.c_str());
        return;
    }

    std::string output;
    char readBuf[4096];
    while (size_t bytesRead = fread(readBuf, 1, sizeof(readBuf), pipe)) {
        output.append(readBuf, bytesRead);
    }
    pclose(pipe);

    size_t start = 0;
    while (start < output.size()) {
        size_t end = output.find('\0', start);
        if (end == std::string::npos) {
            end = output.size();
        }
        std::string entry = output.substr(start, end - start);
        start = (end < output.size()) ? end + 1 : output.size();

        size_t equalPos = entry.find('=');
        if (equalPos == std::string::npos) {
            continue;
        }
        setenv(entry.substr(0, equalPos).c_str(), entry.substr(equalPos + 1).c_str(), 1);
    }

    INFOLOG("[ModelLoader] env script sourced: %s", scriptPath.c_str());
}

// ===== ELF 架构 preflight =====

#ifdef __linux__

#if defined(__x86_64__)
constexpr int kHostElfMachine = EM_X86_64;
constexpr const char* kHostArchName = "x86_64";
#elif defined(__aarch64__)
constexpr int kHostElfMachine = EM_AARCH64;
constexpr const char* kHostArchName = "aarch64";
#else
constexpr int kHostElfMachine = 0;
constexpr const char* kHostArchName = "unknown";
#endif

/// 读取 .so 的 ELF class 与 e_machine
bool ReadElfHeader(const std::string& libPath, int& elfClass, int& elfMachine)
{
    int fd = ::open(libPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;

    // 用 Elf64_Ehdr 而非 unsigned char[]：EI_CLASS 与 e_machine 偏移在 32/64 位
    // ELF 中一致，统一按 64 位读取即可；ARM 平台要求对齐（-Wcast-align）。
    Elf64_Ehdr ehdr;
    ssize_t n = ::read(fd, &ehdr, sizeof(ehdr));
    ::close(fd);
    if (n < static_cast<ssize_t>(sizeof(ehdr))) return false;

    const auto* raw = reinterpret_cast<const unsigned char*>(&ehdr);
    if (raw[EI_MAG0] != ELFMAG0 || raw[EI_MAG1] != ELFMAG1 ||
        raw[EI_MAG2] != ELFMAG2 || raw[EI_MAG3] != ELFMAG3) {
        return false;
    }
    elfClass = static_cast<int>(raw[EI_CLASS]);
    elfMachine = static_cast<int>(ehdr.e_machine);
    return true;
}

#endif  // __linux__

/// dlopen 前置架构检查：宿主与 .so 架构不匹配时返回 false（避免 SIGILL）。
/// 非 Linux 或无法读取 ELF 时回退 true（不阻断，依赖 dlopen 自身报错）。
bool CheckLibArchCompatible(const std::string& libPath)
{
#ifdef __linux__
    int elfClass = 0;
    int elfMachine = 0;
    if (!ReadElfHeader(libPath, elfClass, elfMachine)) {
        WARNLOG("[ModelLoader] preflight: cannot read ELF header, fallback to dlopen: %s",
                libPath.c_str());
        return true;
    }

    const char* classStr = (elfClass == ELFCLASS64) ? "64-bit" :
                           (elfClass == ELFCLASS32) ? "32-bit" : "unknown";
    INFOLOG("[ModelLoader] preflight: %s ELF=%s e_machine=%d (host=%s e_machine=%d)",
            libPath.c_str(), classStr, elfMachine, kHostArchName, kHostElfMachine);

    if (kHostElfMachine != 0 && elfMachine != kHostElfMachine) {
        ERRLOG("[ModelLoader] ARCH MISMATCH: library e_machine=%d but host=%s(%d), skip dlopen: %s",
               elfMachine, kHostArchName, kHostElfMachine, libPath.c_str());
        return false;
    }
#else
    (void)libPath;
#endif
    return true;
}

}  // namespace

// ===== ModelLoader 实现 =====

ModelLoader::ModelLoader() = default;

ModelLoader::~ModelLoader()
{
    if (m_dlHandle) {
        dlclose(m_dlHandle);
    }
}

std::unique_ptr<ModelLoader> ModelLoader::Load(const std::string& modelDir,
                                                const std::string& catalogPath)
{
    fs::path dir(modelDir);
    fs::path jsonPath = dir / "model_info.json";

    // 1. 读取 model_info.json
    std::string rawContent;
    std::string readError;
    if (!ReadFileContent(jsonPath, rawContent, readError)) {
        ERRLOG("[ModelLoader] %s", readError.c_str());
        return nullptr;
    }

    // 2. 解析 JSON（捕获异常，避免跨 C ABI/.so 边界抛出导致 std::terminate）
    nlohmann::json modelJson;
    try {
        modelJson = nlohmann::json::parse(rawContent);
    } catch (const std::exception& e) {
        ERRLOG("[ModelLoader] invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return nullptr;
    }
    const std::string normalizedJson = modelJson.dump();

    // 3. 解析字段
    ParsedModelInfo parsed;
    std::string parseError;
    if (!parsed.Parse(modelJson, parseError)) {
        ERRLOG("[ModelLoader] %s", parseError.c_str());
        return nullptr;
    }

    auto loader = std::unique_ptr<ModelLoader>(new ModelLoader());

    // 4. pluginId（规范化 JSON 的 SHA256 前 16 字节，对原始空白不敏感）
    loader->m_pluginId = ComputeModelId(normalizedJson);
    loader->m_modelInfoJson = normalizedJson;
    loader->m_pluginVersion = std::move(parsed.pluginVersion);
    loader->m_algorithms = std::move(parsed.algorithms);
    loader->m_isCstr = parsed.isCstr;

    INFOLOG("[ModelLoader] pluginId=%s algorithms=%zu",
            loader->m_pluginId.c_str(), loader->m_algorithms.size());

    // 5. catalog 匹配
    if (!catalogPath.empty()) {
        BenchmarkCatalog catalog;
        if (ParseBenchmarkCatalog(catalogPath, catalog)) {
            loader->m_catalogId = MatchSingleModel(catalog, modelJson);
            if (loader->m_catalogId >= 0) {
                INFOLOG("[ModelLoader] Catalog matched: pluginId=%s -> id=%d",
                        loader->m_pluginId.c_str(), loader->m_catalogId);
            }
        }
    }

    // 6. 构建 .so 路径（用 fs::path 组合，避免手拼穿越）
    std::error_code pathError;
    fs::path pluginBaseDir = fs::canonical(dir, pathError);
    if (pathError) pluginBaseDir = fs::absolute(dir);

    if (parsed.libraryName.empty()) {
        ERRLOG("[ModelLoader] dynamic_link_lib_name is empty");
        return nullptr;
    }
    fs::path libPath = pluginBaseDir / "lib" / parsed.libraryName;
    std::string libPathStr = libPath.string();

    // 7. 环境注入
    if (!parsed.envScript.empty()) {
        fs::path envPath = pluginBaseDir / parsed.envScript;
        if (fs::exists(envPath)) {
            SourceEnvScript(envPath.string());
        } else {
            WARNLOG("[ModelLoader] env_script not found: %s", envPath.string().c_str());
        }
    }

    // 8. preflight 架构检查 -> dlopen
    if (!fs::exists(libPath)) {
        ERRLOG("[ModelLoader] algorithm .so not found: %s", libPathStr.c_str());
        return nullptr;
    }
    if (!CheckLibArchCompatible(libPathStr)) {
        return nullptr;  // 架构不匹配，已记日志，避免 dlopen 触发 SIGILL
    }
    loader->m_dlHandle = dlopen(libPathStr.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!loader->m_dlHandle) {
        ERRLOG("[ModelLoader] dlopen failed: %s - %s", libPathStr.c_str(), dlerror());
        return nullptr;
    }

    // 9. dlsym
    if (parsed.calcFunctionName.empty()) {
        ERRLOG("[ModelLoader] calc_function_name not set");
        return nullptr;
    }
    loader->m_funcPtr = dlsym(loader->m_dlHandle, parsed.calcFunctionName.c_str());
    if (!loader->m_funcPtr) {
        ERRLOG("[ModelLoader] dlsym failed: %s - %s",
               parsed.calcFunctionName.c_str(), dlerror());
        return nullptr;
    }
    INFOLOG("[ModelLoader] dlsym OK: %s", parsed.calcFunctionName.c_str());

    INFOLOG("[ModelLoader] init complete: pluginId=%s algorithms=%zu catalogId=%d",
            loader->m_pluginId.c_str(), loader->m_algorithms.size(), loader->m_catalogId);

    return loader;
}

int ModelLoader::Execute(const std::string& inputJson, std::string& outputJson)
{
    // 调用约定由 model_info.json 的 calc_func_signature 决定：
    //   - cstr:       int(const char*, char**)    -- 输出为 malloc 的 C 字符串，调用方 free
    //   - string_ref: int(const std::string&, std::string&)  -- 默认
    // 注意：string_ref 分支要求宿主二进制与算法 .so 使用相同的 std::string ABI
    //       （同 libstdc++ major），calc_func_signature 必须与 .so 实际符号一致，
    //       否则 reinterpret_cast 调用为未定义行为。
    if (m_isCstr) {
        char* rawOutput = nullptr;
        int returnCode = reinterpret_cast<int (*)(const char*, char**)>(m_funcPtr)(
            inputJson.c_str(), &rawOutput);
        if (rawOutput) {
            if (returnCode == 0) outputJson.assign(rawOutput);
            free(rawOutput);
        }
        return returnCode;
    }
    return reinterpret_cast<int (*)(const std::string&, std::string&)>(m_funcPtr)(
        inputJson, outputJson);
}

}  // namespace dcp
