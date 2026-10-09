#ifndef DCP_PLUGINS_ACOUSTIC_ACOUSTIC_CONFIGURATION_H
#define DCP_PLUGINS_ACOUSTIC_ACOUSTIC_CONFIGURATION_H

#include <filesystem>

#include "acoustic/Preparation/AcousticDataCatalog.h"

namespace dcp {
class YamlReader;
}
namespace dcp::plugin {
/** @brief 读取服务器datasets清单，路径相对配置文件解析；非法项抛出配置异常。
 * 只由启用calculate的实例调用，求解实例不要求此配置或任何环境文件。
 */
acoustic::AcousticDataCatalog ReadAcousticDataCatalog(
    const YamlReader& reader, const std::filesystem::path& configPath
);
}  // namespace dcp::plugin
#endif