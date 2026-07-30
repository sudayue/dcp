/**
 * @file ModelPackageParser.h
 * @brief 模型包元数据解析接口
 */

#ifndef DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_PACKAGE_PARSER_H
#define DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_PACKAGE_PARSER_H

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plugins/Model/Package/ModelPackageInfo.h"

namespace dcp {

/**
 * @struct ModelPackageDescriptor
 * @brief 描述经过校验和规范化的模型包元数据
 */
struct ModelPackageDescriptor
{
    std::string modelName;
    std::string metadataDigest;
    std::string runtimeVersion;
    std::string modelInfoJson;
    ModelPackageInfo packageInfo;
    std::vector<std::string> algorithms;
    std::string libraryName;
    std::string calculationFunctionName;
    std::string calculationFunctionSignature;
    size_t maxPayloadBytes = 16 * 1024 * 1024;
    size_t maxResultBytes = 32 * 1024 * 1024;
    size_t maxConcurrency = 1;
    size_t maxQueueDepth = 64;
};

/**
 * @struct ModelPackageParseResult
 * @brief 模型包解析结果，统一承载成功值或中文错误信息
 */
struct ModelPackageParseResult
{
    std::optional<ModelPackageDescriptor> descriptor;
    std::string error;

    /** @brief 判断解析是否成功。 */
    bool IsSuccess() const { return descriptor.has_value(); }
};

/**
 * @class ModelPackageParser
 * @brief 读取并校验 model_info.json，不执行动态库加载
 */
class ModelPackageParser
{
public:
    /**
     * @brief 解析指定模型包
     * @param modelDirectory 模型包根目录
     * @return 包含模型描述或中文错误的解析结果
     */
    static ModelPackageParseResult Parse(std::string_view modelDirectory);
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_PACKAGE_PARSER_H
