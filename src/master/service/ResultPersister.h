/**
 * @file service/ResultPersister.h
 * @brief 作业结果持久化器
 *
 * 从 JobRoutine 中提取的结果处理逻辑，负责：
 * - 文件引用类型结果的落盘与路径安全检查
 * - JSON/Text 类型结果的内存存储
 */

#ifndef DCP_MASTER_RESULT_PERSISTER_H
#define DCP_MASTER_RESULT_PERSISTER_H

#include <string>

#include "plugin_runtime.pb.h"
#include "runtime/JobRuntime.h"

namespace dcp {

/**
 * @brief 结果持久化器
 *
 * 封装结果文件的落盘逻辑，从 MasterServiceImpl::JobRoutine 中提取。
 * 纯函数风格，无内部状态。
 */
class ResultPersister {
public:
    /**
     * @brief 持久化执行结果到 JobRuntime
     *
     * @param jobId 作业 ID
     * @param outputDir 输出根目录
     * @param algoResult 算法返回的结果
     * @param jobRuntime 作业运行时管理器
     */
    static void Persist(const std::string& jobId,
                        const std::string& outputDir,
                        const dcp::plugin::v1::AlgorithmResult& algoResult,
                        JobRuntime* jobRuntime);

private:
    static void PersistFileRef(const std::string& jobId,
                               const std::string& outputDir,
                               const dcp::plugin::v1::AlgorithmResult& algoResult,
                               JobRuntime* jobRuntime);

    static void PersistInline(const std::string& jobId,
                              const dcp::plugin::v1::AlgorithmResult& algoResult,
                              JobRuntime* jobRuntime);

    static bool IsSafeFilenameComponent(const std::string& name);
};

}  // namespace dcp

#endif  // DCP_MASTER_RESULT_PERSISTER_H
