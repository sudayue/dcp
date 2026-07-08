/**
 * @file DylibLoader.cpp
 * @brief dlopen 封装实现
 */

#include "DylibLoader.h"

#include <filesystem>

#include "Log/Log.h"

namespace fs = std::filesystem;

namespace dcp {

void* DylibLoader::SafeDlopen(const std::string& libPath, int flags)
{
    if (!fs::exists(libPath)) {
        ERRLOG("[DylibLoader] file not found: %s", libPath.c_str());
        return nullptr;
    }

    void* handle = ::dlopen(libPath.c_str(), flags);
    if (!handle) {
        ERRLOG("[DylibLoader] dlopen failed: %s (%s)", libPath.c_str(), ::dlerror());
    }
    return handle;
}

}  // namespace dcp
