/** @brief 运维投影数据库配置值 */
#ifndef DCP_PLATFORM_RUNTIME_PROJECTION__RUNTIME_DB_OPTIONS_H
#define DCP_PLATFORM_RUNTIME_PROJECTION__RUNTIME_DB_OPTIONS_H
#include <filesystem>
#include <string>

namespace dcp {
inline constexpr const char* kDefaultRuntimeDbPath = "data/plugin_runtime.db";
struct RuntimeDbOptions
{
    std::filesystem::path dbPath = kDefaultRuntimeDbPath;
    std::string mode = "master";
};
}  // namespace dcp
#endif
