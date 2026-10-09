#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_TYPES_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_TYPES_H
namespace dcp {
enum class NodeExecutionState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

}  // namespace dcp
#endif
