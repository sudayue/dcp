/** @brief 由服务和在途预留共享持有的目录同步所有者 */
#ifndef DCP_PLATFORM_NODE_NODE_DIRECTORY_OWNER_H
#define DCP_PLATFORM_NODE_NODE_DIRECTORY_OWNER_H
#include <chrono>
#include <functional>

#include <bthread/mutex.h>

#include "NodeDirectory.h"

namespace dcp {
struct NodeDirectoryOwner
{
    explicit NodeDirectoryOwner(std::chrono::milliseconds timeout)
        : directory(timeout)
    {
    }
    bthread::Mutex mutex;
    NodeDirectory directory;
    // 独立通知锁让停止清除端口时等待在途回调；不在目录锁内调用消费者。
    bthread::Mutex notificationMutex;
    std::function<void()> capacityChanged;
    void NotifyCapacityChanged() noexcept;
};
}  // namespace dcp
#endif
