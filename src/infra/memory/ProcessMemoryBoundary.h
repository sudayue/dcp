#ifndef DCP_INFRA_MEMORY_PROCESS_MEMORY_BOUNDARY_H
#define DCP_INFRA_MEMORY_PROCESS_MEMORY_BOUNDARY_H

#include <cstddef>
#include <filesystem>

namespace dcp::memory {
/** @brief 内存边界核验所读取的受信任进程视图；默认使用当前进程的 proc 文件。
 * 自定义路径用于明确的文件系统视图及隔离测试，不从环境变量接受绕过入口。
 */
struct ProcessMemorySources
{
    std::filesystem::path membership = "/proc/self/cgroup";
    std::filesystem::path mounts = "/proc/self/mountinfo";
    std::filesystem::path swaps = "/proc/swaps";
};

/** @brief 正式程序在加载算法或启动服务前自动识别 cgroup v1/v2 并核对实际硬边界。
 * v1 要求内存与 memory+swap 合计均不超过 H；无 memsw 能力时仅接受系统未启用 swap。
 * 边界、层级或必要控制能力不可兑现时抛出异常。
 */
void VerifyProcessMemoryBoundary(std::size_t hardLimit);

/** @brief 使用调用方提供的受信任进程文件视图执行同一完整边界核验。 */
void VerifyProcessMemoryBoundary(std::size_t hardLimit, const ProcessMemorySources& sources);
}  // namespace dcp::memory

#endif  // DCP_INFRA_MEMORY_PROCESS_MEMORY_BOUNDARY_H
