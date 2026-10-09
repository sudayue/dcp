/**
 * @file ModelPackage.h
 * @brief 既定外部 Model 包的元数据、文件路径与内容摘要。
 */
#ifndef DCP_PLUGINS_MODEL_MODEL_PACKAGE_H
#define DCP_PLUGINS_MODEL_MODEL_PACKAGE_H

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace dcp::plugin {

/** @brief 外部算法实际声明的函数 ABI。 */
enum class ModelAbi
{
    kStringRef,
    kCstr,
};

/**
 * @brief 已通过元数据与包内路径校验的 Model 包。
 * @note 不包含 DCP 身份、实例或运行线程；发布后的包应保持只读。
 */
struct ModelPackage
{
    std::filesystem::path directory;
    std::filesystem::path libraryPath;
    std::string externalName;
    std::string externalVersion;
    std::string runtimeVersion;
    std::string normalizedName;
    std::string packageDigest;
    std::string functionName;
    std::vector<std::string> algorithms;
    ModelAbi abi = ModelAbi::kStringRef;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;

    /**
     * @brief 读取 model_info.json 并校验 lib/ 内的算法路径，计算全包 SHA-256。
     * @param directory 解包后的 Model 根目录。
     * @param error 失败说明；成功时为空。
     * @return 已校验的包；格式、容量或文件错误时返回 std::nullopt。
     * @note 摘要按相对文件名排序，包含文件名、长度及原始内容；不包含权限与修改时间。
     */
    static std::optional<ModelPackage> Read(const std::filesystem::path& directory, std::string& error);
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_PACKAGE_H
