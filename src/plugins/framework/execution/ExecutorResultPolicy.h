#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTOR_RESULT_POLICY_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTOR_RESULT_POLICY_H

#include <cstddef>

#include "plugins/framework/api/ExecutorOutcome.h"

namespace dcp::plugin {
/** @brief 约束候选成功字节、失败码和诊断保留；不建立回执、不发布数据、不提交终态。
 * 超大成功转为 execution_failed；超额诊断释放全部存储，消息最多保留 4KiB；短元数据也压紧过量容量。
 * 两种机制与统一入口使用同一规则，线上 codec 继续独立复核封装预算。
 */
ExecutorOutcome BoundCandidateResult(ExecutorOutcome result, std::size_t maxResultSize);
}  // namespace dcp::plugin
#endif
