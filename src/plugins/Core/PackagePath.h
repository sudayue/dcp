/**
 * @file PackagePath.h
 * @brief 插件包内路径包含性校验（拒绝绝对路径、父目录组件与越界引用）
 */

#ifndef DCP_PLUGINS_CORE_PACKAGE_PATH_H
#define DCP_PLUGINS_CORE_PACKAGE_PATH_H

#include <filesystem>
#include <string>

namespace dcp::plugin {

/**
 * @brief 校验 relativePath 严格位于 packageRoot 内，并解析出规范绝对路径
 *
 * 供 ModelExecutor 与 HostExecutor 加载包内动态库前统一设防：
 * 拒绝空路径、绝对路径、`..` 组件以及规范化后越出包根的引用。
 *
 * @param packageRoot 包根目录
 * @param relativePath 清单声明的包内相对路径（如 library）
 * @param resolvedPath 输出：canonical 后的包内绝对路径
 * @param error 失败时的错误说明
 * @return 校验与解析是否成功
 */
bool ResolveContainedPath(const std::filesystem::path& packageRoot, const std::filesystem::path& relativePath,
                          std::filesystem::path& resolvedPath, std::string& error);

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PACKAGE_PATH_H
