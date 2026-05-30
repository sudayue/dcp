/**
 * @file service/ResultPersister.h
 * @brief 作业结果持久化器
 *
 * 将算法执行结果持久化到 JobRuntime。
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
 * 封装结果持久化逻辑，从 MasterServiceImpl::JobRoutine 中提取。
 * 纯函数风格，无内部状态。
 */
class ResultPersister {
public:
    /**
     * @brief 持久化执行结果到 JobRuntime
     *
     * @param jobId 作业 ID
     * @param algoResult 算法返回的结果
     * @param jobRuntime 作业运行时管理器
     */
    static void Persist(const std::string& jobId,
                        const dcp::plugin::v1::AlgorithmResult& algoResult,
                        JobRuntime* jobRuntime);
};

}  // namespace dcp

#endif  // DCP_MASTER_RESULT_PERSISTER_H
