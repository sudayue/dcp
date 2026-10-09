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
#include "contracts/ExecutionContract.h"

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
     * @param maxResultBytes 输出上限，必须小于 size_t 最大值。
     * @return 成功载荷或统一错误；非零算法返回码及输出保留为有限诊断。
     * @note cstr 输入不允许嵌入 NUL；异常路径也负责 free 已交付的输出。
     */
    execution_contract::ExecutionOutcome Invoke(const std::string& input, std::size_t maxResultBytes) const;

private:
    struct Impl;
    explicit ModelLibrary(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_LIBRARY_H
