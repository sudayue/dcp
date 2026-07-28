/**
 * @file SharedLibraryHandle.h
 * @brief 模型动态库路径校验与生命周期管理接口
 */

#ifndef DCP_PLUGINS_MODEL_HOST_LOADER_SHARED_LIBRARY_HANDLE_H
#define DCP_PLUGINS_MODEL_HOST_LOADER_SHARED_LIBRARY_HANDLE_H

#include <filesystem>
#include <memory>
#include <string>

namespace dcp {

struct SharedLibraryLoadResult;

/**
 * @struct SharedLibraryLoadRequest
 * @brief 动态库及入口符号加载请求
 */
struct SharedLibraryLoadRequest
{
    std::filesystem::path packageLibraryDirectory;
    std::string libraryName;
    std::string symbolName;
};

/**
 * @class SharedLibraryHandle
 * @brief 校验模型包路径并以 RAII 管理 dlopen 句柄
 */
class SharedLibraryHandle
{
public:
    ~SharedLibraryHandle();

    SharedLibraryHandle(const SharedLibraryHandle&) = delete;
    SharedLibraryHandle& operator=(const SharedLibraryHandle&) = delete;
    SharedLibraryHandle(SharedLibraryHandle&&) = delete;
    SharedLibraryHandle& operator=(SharedLibraryHandle&&) = delete;

    /**
     * @brief 加载模型动态库并解析入口符号
     * @param request 聚合后的加载参数
     * @return 包含句柄或中文错误的加载结果
     */
    static SharedLibraryLoadResult Load(const SharedLibraryLoadRequest& request);

    /** @brief 获取已经解析的入口符号。 */
    void* GetSymbol() const { return m_symbol; }

private:
    /**
     * @brief 接管原生动态库句柄及其入口符号
     * @param handle dlopen 返回的独占句柄
     * @param symbol dlsym 返回的非拥有入口指针
     */
    SharedLibraryHandle(void* handle, void* symbol);

    void* m_handle = nullptr;
    void* m_symbol = nullptr;
};

/**
 * @struct SharedLibraryLoadResult
 * @brief 动态库加载结果，统一承载所有权或中文错误信息
 */
struct SharedLibraryLoadResult
{
    std::unique_ptr<SharedLibraryHandle> library;
    std::string error;

    /** @brief 判断加载是否成功。 */
    bool IsSuccess() const { return library != nullptr; }
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_LOADER_SHARED_LIBRARY_HANDLE_H
