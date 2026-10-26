/**
 * @file ModelPackage.h
 * @brief 既定外部 Model 包的元数据与算法路径。
 */
#ifndef DCP_PLUGINS_MODEL_MODEL_PACKAGE_H
#define DCP_PLUGINS_MODEL_MODEL_PACKAGE_H

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

#include "contracts/PluginContract.h"

namespace dcp::plugin {

/** @brief 外部算法实际声明的函数 ABI。 */
enum class ModelAbi
{
    kStringRef,
    kCstr,
};

/**
 * @brief 已通过元数据与包内路径校验的 Model 包。
 * @note 类型为必填包事实，可选 id 仅用于与目录核对；不查询静态身份或维护实例，模型版本用于运行发布。
 */
struct ModelPackage
{
    std::filesystem::path libraryPath;
    std::string externalName;
    std::string modelVersion;    ///< 规范化模型版本，用于运行发布。
    std::string runtimeVersion;  ///< 包内运行库版本，仅用于描述，不参与静态身份匹配。
    std::string functionType;
    std::optional<std::string> declaredIdentity;
    std::string functionName;
    ModelAbi abi = ModelAbi::kStringRef;
    int successCode = 0;  ///< 导出函数的唯一成功返回码，对应 success_return_codes，缺省为 0。
    std::size_t maxPayloadSize = 16 * 1024 * 1024;  ///< Model 单次输入正文容量上限，单位字节。
    std::size_t maxResultSize = 64 * 1024 * 1024;   ///< Model 单次结果容量上限，单位字节。
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;

    /**
     * @brief 读取 model_info.json 并校验 lib/ 内的算法路径。
     * @param directory 解包后的 Model 根目录。
     * @param error 失败说明；成功时为空。
     * @return 已校验的包；格式、容量或文件错误时返回 std::nullopt。
     */
    static std::optional<ModelPackage> Read(const std::filesystem::path& directory, std::string& error);
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_PACKAGE_H
