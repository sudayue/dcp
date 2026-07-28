/**
 * @file SharedLibraryHandle.cpp
 * @brief 模型动态库路径校验与生命周期管理实现
 */

#include "SharedLibraryHandle.h"

#include <filesystem>
#include <string>

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef __linux__
#include <elf.h>
#endif

namespace dcp {
namespace {

namespace fs = std::filesystem;

/**
 * @brief 解析模型包内路径并拒绝绝对路径、父目录穿越及符号链接越界
 * @param packageRoot 已存在的模型包根目录
 * @param relativePath model_info.json 声明的相对路径
 * @param resolvedPath 输出规范化后的真实路径
 * @param error 输出中文错误信息
 * @return 路径存在且位于模型包内时返回 true
 */
bool ResolveContainedPath(const fs::path& packageRoot, const fs::path& relativePath, fs::path& resolvedPath,
                          std::string& error)
{
    if (relativePath.empty() || relativePath.is_absolute()) {
        error = "模型包路径必须是非空相对路径: " + relativePath.string();
        return false;
    }
    for (const auto& pathComponent : relativePath) {
        if (pathComponent == "..") {
            error = "模型包路径禁止包含父目录组件: " + relativePath.string();
            return false;
        }
    }

    std::error_code filesystemError;
    const fs::path canonicalRoot = fs::canonical(packageRoot, filesystemError);
    if (filesystemError) {
        error = "无法解析模型包目录: " + packageRoot.string() + ": " + filesystemError.message();
        return false;
    }
    resolvedPath = fs::canonical(canonicalRoot / relativePath, filesystemError);
    if (filesystemError) {
        error = "无法解析模型包内路径: " + relativePath.string() + ": " + filesystemError.message();
        return false;
    }

    auto rootComponent = canonicalRoot.begin();
    auto candidateComponent = resolvedPath.begin();
    for (; rootComponent != canonicalRoot.end(); ++rootComponent, ++candidateComponent) {
        if (candidateComponent == resolvedPath.end() || *candidateComponent != *rootComponent) {
            error = "模型包路径越界: " + relativePath.string();
            return false;
        }
    }
    return true;
}

#ifdef __linux__

#if defined(__x86_64__)
constexpr int kHostElfMachine = EM_X86_64;
constexpr int kHostElfClass = ELFCLASS64;
constexpr const char* kHostArchitectureName = "x86_64";
#elif defined(__aarch64__)
constexpr int kHostElfMachine = EM_AARCH64;
constexpr int kHostElfClass = ELFCLASS64;
constexpr const char* kHostArchitectureName = "aarch64";
#else
constexpr int kHostElfMachine = 0;
constexpr int kHostElfClass = 0;
constexpr const char* kHostArchitectureName = "unknown";
#endif

/**
 * @brief 读取动态库 ELF 类型及机器架构
 * @param libraryPath 动态库路径
 * @param elfClass 输出 ELF 位数类型
 * @param elfMachine 输出 ELF 机器架构
 * @return 成功读取合法 ELF 头时返回 true
 */
bool ReadElfHeader(const std::string& libraryPath, int& elfClass, int& elfMachine)
{
    const int fileDescriptor = ::open(libraryPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fileDescriptor < 0) {
        return false;
    }

    Elf64_Ehdr elfHeader;
    const ssize_t bytesRead = ::read(fileDescriptor, &elfHeader, sizeof(elfHeader));
    ::close(fileDescriptor);
    if (bytesRead < static_cast<ssize_t>(sizeof(elfHeader))) {
        return false;
    }

    const auto* rawHeader = reinterpret_cast<const unsigned char*>(&elfHeader);
    if (rawHeader[EI_MAG0] != ELFMAG0 || rawHeader[EI_MAG1] != ELFMAG1 || rawHeader[EI_MAG2] != ELFMAG2 ||
        rawHeader[EI_MAG3] != ELFMAG3) {
        return false;
    }
    elfClass = static_cast<int>(rawHeader[EI_CLASS]);
    elfMachine = static_cast<int>(elfHeader.e_machine);
    return true;
}

#endif

/**
 * @brief 检查动态库架构是否与宿主兼容
 * @param libraryPath 动态库路径
 * @param error 不兼容时写入中文错误信息
 * @return 兼容或无法预检时返回 true，明确不兼容时返回 false
 */
bool CheckLibraryArchitecture(const std::string& libraryPath, std::string& error)
{
#ifdef __linux__
    int elfClass = 0;
    int elfMachine = 0;
    if (!ReadElfHeader(libraryPath, elfClass, elfMachine)) {
        return true;
    }
    if ((kHostElfClass != 0 && elfClass != kHostElfClass) || (kHostElfMachine != 0 && elfMachine != kHostElfMachine)) {
        error = "算法库架构不兼容: library_class=" + std::to_string(elfClass) +
                " library_machine=" + std::to_string(elfMachine) + " host=" + kHostArchitectureName + "(" +
                std::to_string(kHostElfMachine) + ") path=" + libraryPath;
        return false;
    }
#else
    (void)libraryPath;
    (void)error;
#endif
    return true;
}

}  // namespace

SharedLibraryHandle::SharedLibraryHandle(void* handle, void* symbol) : m_handle(handle), m_symbol(symbol) {}

SharedLibraryHandle::~SharedLibraryHandle()
{
    if (m_handle != nullptr) {
        dlclose(m_handle);
    }
}

SharedLibraryLoadResult SharedLibraryHandle::Load(const SharedLibraryLoadRequest& request)
{
    if (request.libraryName.empty()) {
        return {nullptr, "dynamic_link_lib_name 不能为空"};
    }
    if (request.symbolName.empty()) {
        return {nullptr, "calc_function_name 不能为空"};
    }

    fs::path libraryPath;
    std::string error;
    if (!ResolveContainedPath(request.packageLibraryDirectory, request.libraryName, libraryPath, error)) {
        return {nullptr, "算法动态库路径无效: " + error};
    }
    const std::string libraryPathString = libraryPath.string();
    if (!CheckLibraryArchitecture(libraryPathString, error)) {
        return {nullptr, std::move(error)};
    }

    void* handle = dlopen(libraryPathString.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* loadError = dlerror();
        return {nullptr, "dlopen 加载失败: path=" + libraryPathString +
                             " error=" + (loadError == nullptr ? "未知错误" : loadError)};
    }

    dlerror();
    void* symbol = dlsym(handle, request.symbolName.c_str());
    const char* symbolError = dlerror();
    if (symbolError != nullptr) {
        const std::string message = "dlsym 查找函数失败: function=" + request.symbolName + " error=" + symbolError;
        dlclose(handle);
        return {nullptr, message};
    }
    return {std::unique_ptr<SharedLibraryHandle>(new SharedLibraryHandle(handle, symbol)), ""};
}

}  // namespace dcp
