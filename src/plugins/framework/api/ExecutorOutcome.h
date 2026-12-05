#ifndef DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H
#define DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H

#include <functional>

#include <dcp/plugin/Plugin.h>

namespace dcp::plugin {
/** @brief 一次候选结果交付；可内联完成，回调和捕获销毁必须在 Runtime 锁外。 */
using ExecutorDone = std::function<void(ExecutorOutcome)>;

}  // namespace dcp::plugin

#endif
