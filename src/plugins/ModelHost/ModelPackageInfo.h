/**
 * @file ModelPackageInfo.h
 * @brief ModelHost 模型包身份字段
 */

#ifndef DCP_PLUGINS_MODEL_HOST_MODEL_PACKAGE_INFO_H
#define DCP_PLUGINS_MODEL_HOST_MODEL_PACKAGE_INFO_H

#include <string>

namespace dcp {

/**
 * @struct ModelPackageInfo
 * @brief model_info.json 中参与权威身份解析的原始字段
 *
 * identityVersion 来源于 model_version（缺失时回退 version），与运行时上报的
 * plugin_version 不是同一领域概念。所有字段由 ModelRegistry 统一规范化。
 */
struct ModelPackageInfo
{
    std::string name;
    std::string identityVersion;
    std::string functionType;
    std::string theory;
    std::string institution;
    std::string operatingSystem;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_MODEL_PACKAGE_INFO_H
