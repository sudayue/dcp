/**
 * @file PackagePath.cpp
 * @brief 插件包内路径包含性校验实现
 */

#include "PackagePath.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

}  // namespace

bool ResolveContainedPath(const fs::path& packageRoot, const fs::path& relativePath, fs::path& resolvedPath,
                          std::string& error)
{
    if (relativePath.empty() || relativePath.is_absolute()) {
        error = "插件包路径必须是非空相对路径: " + relativePath.string();
        return false;
    }
    for (const auto& pathComponent : relativePath) {
        if (pathComponent == "..") {
            error = "插件包路径禁止包含父目录组件: " + relativePath.string();
            return false;
        }
    }
    std::error_code filesystemError;
    const fs::path canonicalRoot = fs::canonical(packageRoot, filesystemError);
    if (filesystemError) {
        error = "无法解析插件包目录: " + packageRoot.string() + ": " + filesystemError.message();
        return false;
    }
    resolvedPath = fs::canonical(canonicalRoot / relativePath, filesystemError);
    if (filesystemError) {
        error = "无法解析插件包内路径: " + relativePath.string() + ": " + filesystemError.message();
        return false;
    }
    auto rootComponent = canonicalRoot.begin();
    auto candidateComponent = resolvedPath.begin();
    for (; rootComponent != canonicalRoot.end(); ++rootComponent, ++candidateComponent) {
        if (candidateComponent == resolvedPath.end() || *candidateComponent != *rootComponent) {
            error = "插件包路径越界: " + relativePath.string();
            return false;
        }
    }
    return true;
}

}  // namespace dcp::plugin
