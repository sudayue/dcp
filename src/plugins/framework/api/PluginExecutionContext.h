/** @file PluginExecutionContext.h
 * @brief 同步执行器借用的本地期限与固定执行配置。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONTEXT_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONTEXT_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <limits>
#include <string>

namespace dcp::plugin {

/** @brief 单调时钟仅在本进程使用；停止查询不得保存调用期间借用的对象。 */
struct PluginExecutionContext
{
    /// Runtime 提供的任务溯源身份，不授予执行或取消权限。
    std::string taskId{};
    std::string rootTaskId{};
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::function<bool()> stopRequested;
    std::size_t allowedThreads = 1;
    std::size_t maxResultSize = std::numeric_limits<std::size_t>::max();  ///< 当前操作固定结果容量上限，单位字节。
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONTEXT_H
