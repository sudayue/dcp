/**
 * @file Callback.h
 * @brief 跨组件回调的异常安全调用模板
 */

#ifndef DCP_COMMON_UTIL_CALLBACK_H
#define DCP_COMMON_UTIL_CALLBACK_H

#include <type_traits>
#include <utility>

#include "Log/Log.h"

namespace dcp {

/**
 * @brief 安全调用回调：捕获所有异常并记录日志，绝不向调用方传播
 *
 * 用于“状态已提交、锁外执行 side-effect”的跨组件回调。回调失败只记日志，不得
 * 反向改变已提交的状态，也不得打断调用方流程或破坏计数不变量。析构路径与后台
 * 线程中的回调必须经此包装，避免 std::terminate 或线程意外退出。
 *
 * 对可空回调（如 std::function）自动跳过空值；对不可空回调（如 lambda）直接调用。
 *
 * @param callbackName 回调名（用于日志定位）
 * @param callback 可调用对象
 * @param args 转发给回调的参数
 */
template <typename Callback, typename... Args>
void InvokeCallbackNoThrow(const char* callbackName, Callback&& callback, Args&&... args)
{
    try {
        if constexpr (std::is_constructible_v<bool, std::decay_t<Callback>>) {
            if (!static_cast<bool>(callback)) {
                return;
            }
        }
        std::forward<Callback>(callback)(std::forward<Args>(args)...);
    } catch (const std::exception& error) {
        ERRLOG("回调 [%s] 抛出异常: %s", callbackName, error.what());
    } catch (...) {
        ERRLOG("回调 [%s] 抛出未知异常", callbackName);
    }
}

}  // namespace dcp

#endif  // DCP_COMMON_UTIL_CALLBACK_H
