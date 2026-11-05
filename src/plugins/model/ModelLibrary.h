/**
 * @file ModelLibrary.h
 * @brief 外部 Model 函数 ABI 的独占动态库与调用边界。
 */
#ifndef DCP_PLUGINS_MODEL_MODEL_LIBRARY_H
#define DCP_PLUGINS_MODEL_MODEL_LIBRARY_H

#include <cstddef>
#include <memory>
#include <string>

#include "ModelPackage.h"
#include "plugins/framework/api/ExecutorOutcome.h"

namespace dcp::plugin {

/**
 * @brief 独占算法动态库，隔离外部函数异常与输出所有权。
 * @note 调用期间必须保持本对象存活；析构前由 Runtime 等待真实执行退出。
 *       不承诺外部算法线程安全或强制取消。
 */
class ModelLibrary final
{
public:
    ~ModelLibrary();
    ModelLibrary(const ModelLibrary&) = delete;
    ModelLibrary& operator=(const ModelLibrary&) = delete;

    /** @brief 按已校验包加载动态库与导出函数；失败时返回空并填写 error。 */
    static std::unique_ptr<ModelLibrary> Load(const ModelPackage& package, std::string& error);

    /**
     * @brief 同步调用外部算法，限制结果大小并释放 cstr 返回的内存。
     * @param input 调用期间借用的输入原文。
     * @param maxResultSize 当前启用操作的固定输出上限，单位字节，必须小于 size_t 最大值。
     * @return 匹配包声明成功码的载荷或统一错误；失败时保留原始算法返回码及有限输出诊断。
     *         非成功返回码与失败 JSON 中整数 error_code、非空字符串 error_message 合并为说明；
     *         正文 error_code 不参与成功判定。
     * @note cstr 输入不允许嵌入 NUL；异常路径也负责 free 已交付的输出。
     */
    ExecutorOutcome Invoke(const std::string& input, std::size_t maxResultSize) const;

private:
    struct LibraryCloser
    {
        void operator()(void* handle) const noexcept;
    };
    ModelLibrary(std::unique_ptr<void, LibraryCloser> handle, void* function, ModelAbi abi, int successCode);

    std::unique_ptr<void, LibraryCloser> m_handle;
    void* m_function;  // 借用 m_handle 中的导出符号。
    ModelAbi m_abi;
    int m_successCode;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_LIBRARY_H
