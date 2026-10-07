/** @brief 由服务和在途预留共享持有的目录同步所有者 */
#ifndef DCP_PLATFORM_RUNTIME_NODE__WORKER_DIRECTORY_OWNER_H
#define DCP_PLATFORM_RUNTIME_NODE__WORKER_DIRECTORY_OWNER_H
#include <bthread/mutex.h>

#include "core/node/WorkerDirectory.h"

namespace dcp {
struct WorkerDirectoryOwner
{
    explicit WorkerDirectoryOwner(std::chrono::milliseconds timeout)
        : directory(timeout)
    {
    }
    bthread::Mutex mutex;
    WorkerDirectory directory;
};
}  // namespace dcp
#endif
