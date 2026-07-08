/**
 * @file DylibLoader.h
 * @brief dlopen 封装
 *
 * 零框架依赖。SafeDlopen 检查文件存在后直接 dlopen，失败时记录 dlerror()。
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_LOADER_DYLIB_LOADER_H
#define DCP_PLUGINS_MODEL_MANAGER_LOADER_DYLIB_LOADER_H

#include <dlfcn.h>
#include <string>

namespace dcp {

class DylibLoader {
public:
    /// 安全的 dlopen：先检查文件存在，失败时记录 dlerror()
    static void* SafeDlopen(const std::string& libPath, int flags = RTLD_NOW | RTLD_LOCAL);
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_LOADER_DYLIB_LOADER_H
