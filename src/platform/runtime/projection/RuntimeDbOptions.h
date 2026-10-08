/** @brief 运维投影数据库配置值 */
#ifndef DCP_PLATFORM_RUNTIME_PROJECTION_RUNTIME_DB_OPTIONS_H
#define DCP_PLATFORM_RUNTIME_PROJECTION_RUNTIME_DB_OPTIONS_H
#include <filesystem>
#include <string>

namespace dcp {
inline constexpr const char* kDefaultRuntimeDbPath = "data/platform_runtime_v6.db";
struct RuntimeDbOptions
{
    std::filesystem::path dbPath = kDefaultRuntimeDbPath;
    std::string mode = "master";
};
}  // namespace dcp
#endif
