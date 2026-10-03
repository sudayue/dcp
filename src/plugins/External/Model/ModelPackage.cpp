#include "ModelPackage.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t kMaxMetadataBytes = 1024 * 1024;
constexpr std::size_t kDigestReadBytes = 64 * 1024;

bool IsContained(const fs::path& root, const fs::path& candidate)
{
    auto component = candidate.begin();
    for (const auto& rootComponent : root) {
        if (component == candidate.end() || *component != rootComponent) {
            return false;
        }
        ++component;
    }
    return true;
}

void ValidateMetadataText(const std::string& value, const char* key)
{
    // 动态库路径与符号将进入 C 接口，嵌入 NUL 会让实际加载对象与摘要描述分离。
    if (value.find('\0') != std::string::npos) {
        throw std::invalid_argument(std::string(key) + " 禁止包含 NUL 字节");
    }
}

std::string NormalizeVersion(std::string version)
{
    if (!version.empty() && (version.front() == 'V' || version.front() == 'v')) {
        version.erase(0, 1);
    }
    return version;
}

std::string ReadVersion(const nlohmann::json& metadata, const char* key)
{
    const auto found = metadata.find(key);
    if (found == metadata.end()) {
        return {};
    }
    if (found->is_string()) {
        auto version = found->get<std::string>();
        ValidateMetadataText(version, key);
        return NormalizeVersion(std::move(version));
    }
    if (found->is_array()) {
        for (const auto& version : *found) {
            if (version.is_string()) {
                auto text = version.get<std::string>();
                ValidateMetadataText(text, key);
                return NormalizeVersion(std::move(text));
            }
        }
    }
    throw std::invalid_argument(std::string(key) + " 必须为字符串或版本数组");
}

std::string NormalizeName(const std::string& name)
{
    std::string result;
    bool previousWasSeparator = true;
    for (const unsigned char character : name) {
        if (character < 128 && std::isalnum(character)) {
            result.push_back(static_cast<char>(std::tolower(character)));
            previousWasSeparator = false;
        } else if (!previousWasSeparator) {
            result.push_back('_');
            previousWasSeparator = true;
        }
    }
    if (!result.empty() && result.back() == '_') {
        result.pop_back();
    }
    // 展示名允许中文；这个名称只用于诊断，不能参与 DCP 身份解析。
    if (result.empty()) {
        return name;
    }
    return result;
}

std::size_t ReadSize(const nlohmann::json& metadata, const char* key, std::size_t fallback, bool allowZero = false)
{
    const auto found = metadata.find(key);
    if (found == metadata.end()) {
        return fallback;
    }
    std::uint64_t value = 0;
    if (found->is_number_unsigned()) {
        value = found->get<std::uint64_t>();
    } else if (found->is_number_integer() && found->get<std::int64_t>() >= 0) {
        value = static_cast<std::uint64_t>(found->get<std::int64_t>());
    } else {
        throw std::invalid_argument(std::string(key) + " 必须为非负整数");
    }
    if ((!allowZero && value == 0) || value >= std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument(std::string(key) + " 超出允许范围");
    }
    return static_cast<std::size_t>(value);
}

std::string ReadMetadata(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        throw std::runtime_error("无法打开文件: " + path.string());
    }
    const auto size = stream.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > kMaxMetadataBytes) {
        throw std::runtime_error("model_info.json 大小超过限制");
    }
    std::string content(static_cast<std::size_t>(size), '\0');
    stream.seekg(0);
    stream.read(content.data(), static_cast<std::streamsize>(content.size()));
    if (!stream) {
        throw std::runtime_error("读取 model_info.json 失败");
    }
    return content;
}

std::string ComputeDigest(const fs::path& root)
{
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_symlink() && entry.is_directory()) {
            throw std::invalid_argument("Model 包不支持目录符号链接: " + entry.path().string());
        }
        if (entry.is_regular_file()) {
            if (!IsContained(root, fs::canonical(entry.path()))) {
                throw std::invalid_argument("Model 包文件越界: " + entry.path().string());
            }
            files.push_back(entry.path().lexically_relative(root));
        } else if (!entry.is_directory()) {
            throw std::invalid_argument("Model 包包含无法读取的文件: " + entry.path().string());
        }
    }
    std::sort(files.begin(), files.end(), [](const fs::path& left, const fs::path& right) {
        return left.generic_string() < right.generic_string();
    });
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("无法初始化 Model 包 SHA-256");
    }
    const auto update = [&context](const void* bytes, std::size_t length) {
        if (EVP_DigestUpdate(context.get(), bytes, length) != 1) {
            throw std::runtime_error("计算 Model 包 SHA-256 失败");
        }
    };
    const auto updateLength = [&update](std::uint64_t length) {
        std::array<unsigned char, 8> bytes{};
        for (std::size_t index = 0; index < bytes.size(); ++index) {
            bytes[bytes.size() - index - 1] = static_cast<unsigned char>(length & 0xff);
            length >>= 8;
        }
        update(bytes.data(), bytes.size());
    };
    constexpr std::string_view kDigestDomain = "dcp.model.package.v1";
    update(kDigestDomain.data(), kDigestDomain.size());
    std::array<char, kDigestReadBytes> buffer{};
    for (const auto& relative : files) {
        const auto path = root / relative;
        const auto filename = relative.generic_string();
        const auto expectedSize = fs::file_size(path);
        const auto expectedTime = fs::last_write_time(path);
        updateLength(filename.size());
        update(filename.data(), filename.size());
        updateLength(expectedSize);
        std::ifstream stream(path, std::ios::binary);
        if (!stream) {
            throw std::runtime_error("无法读取 Model 包文件: " + path.string());
        }
        std::uintmax_t actualSize = 0;
        while (stream) {
            stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto readSize = stream.gcount();
            update(buffer.data(), static_cast<std::size_t>(readSize));
            actualSize += static_cast<std::uintmax_t>(readSize);
        }
        if (!stream.eof() || actualSize != expectedSize || fs::file_size(path) != expectedSize ||
            fs::last_write_time(path) != expectedTime) {
            throw std::runtime_error("计算摘要时 Model 包发生变化或读取失败: " + path.string());
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> hash{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(context.get(), hash.data(), &size) != 1 || size != 32) {
        throw std::runtime_error("完成 Model 包 SHA-256 失败");
    }
    constexpr std::string_view kHexDigits = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (unsigned int index = 0; index < size; ++index) {
        result.push_back(kHexDigits[hash[index] >> 4]);
        result.push_back(kHexDigits[hash[index] & 0xf]);
    }
    return result;
}

}  // namespace

std::optional<ModelPackage> ModelPackage::Read(const fs::path& directory, std::string& error)
{
    error.clear();
    try {
        ModelPackage package;
        package.directory = fs::canonical(directory);
        const auto metadata = nlohmann::json::parse(ReadMetadata(package.directory / "model_info.json"));
        package.externalName = metadata.value("name", "");
        ValidateMetadataText(package.externalName, "name");
        if (package.externalName.empty()) {
            throw std::invalid_argument("model_info.json 缺少 name 字段");
        }
        package.normalizedName = NormalizeName(package.externalName);
        package.externalVersion = ReadVersion(metadata, "model_version");
        package.runtimeVersion = ReadVersion(metadata, "version");
        if (package.externalVersion.empty()) {
            package.externalVersion = package.runtimeVersion;
        }
        if (package.externalVersion.empty()) {
            throw std::invalid_argument("model_info.json 缺少 model_version/version 字段");
        }
        if (package.runtimeVersion.empty()) {
            package.runtimeVersion = package.externalVersion;
        }
        const auto libraryText = metadata.value("dynamic_link_lib_name", "");
        ValidateMetadataText(libraryText, "dynamic_link_lib_name");
        const fs::path libraryName(libraryText);
        if (libraryName.empty() || libraryName.is_absolute()) {
            throw std::invalid_argument("dynamic_link_lib_name 必须为非空相对路径");
        }
        for (const auto& component : libraryName) {
            if (component == "..") {
                throw std::invalid_argument("算法动态库路径禁止包含父目录组件");
            }
        }
        const auto libraryRoot = fs::canonical(package.directory / "lib");
        package.libraryPath = fs::canonical(libraryRoot / libraryName);
        if (!IsContained(package.directory, libraryRoot) || !IsContained(libraryRoot, package.libraryPath) ||
            !fs::is_regular_file(package.libraryPath)) {
            throw std::invalid_argument("算法动态库路径越界或不是文件");
        }
        package.functionName = metadata.value("calc_function_name", "");
        ValidateMetadataText(package.functionName, "calc_function_name");
        if (package.functionName.empty()) {
            throw std::invalid_argument("calc_function_name 不能为空");
        }
        const auto signature = metadata.value("calc_func_signature", "string_ref");
        if (signature == "string_ref") {
            package.abi = ModelAbi::kStringRef;
        } else if (signature == "cstr") {
            package.abi = ModelAbi::kCstr;
        } else {
            throw std::invalid_argument("不支持的 calc_func_signature: " + signature);
        }
        if (!metadata.value("ld_library_path", "").empty()) {
            throw std::invalid_argument("不支持运行期 ld_library_path，请为算法库配置基于 $ORIGIN 的 RUNPATH");
        }
        const auto functions = metadata.find("function");
        if (functions != metadata.end() && functions->is_array()) {
            for (const auto& function : *functions) {
                if (function.is_string()) {
                    package.algorithms.push_back(function.get<std::string>());
                }
            }
        }
        if (package.algorithms.empty()) {
            package.algorithms.push_back(package.externalName);
        }
        std::sort(package.algorithms.begin(), package.algorithms.end());
        package.algorithms.erase(std::unique(package.algorithms.begin(), package.algorithms.end()),
                                 package.algorithms.end());
        package.maxPayloadBytes = ReadSize(metadata, "max_payload_bytes", package.maxPayloadBytes);
        package.maxResultBytes = ReadSize(metadata, "max_result_bytes", package.maxResultBytes);
        package.maxRunning = ReadSize(metadata, "max_concurrency", package.maxRunning);
        package.maxQueued = ReadSize(metadata, "max_queue_depth", package.maxQueued, true);
        package.packageDigest = ComputeDigest(package.directory);
        return package;
    } catch (const nlohmann::json::exception& fieldError) {
        error = "model_info.json 格式或字段类型无效: " + std::string(fieldError.what());
    } catch (const std::exception& failure) {
        error = failure.what();
    }
    return std::nullopt;
}

}  // namespace dcp::plugin
