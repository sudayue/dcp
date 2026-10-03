#ifndef DCP_ACOUSTIC_PROGRESS_H
#define DCP_ACOUSTIC_PROGRESS_H

#include <cstddef>

namespace dcp::acoustic {
enum class CalculationStage
{
    kPreparing,
    kCalculating,
    kCompleted
};
/** @brief 可观察的本地阶段和计数；不声称拥有射线级进度。 */
struct Progress
{
    CalculationStage stage = CalculationStage::kPreparing;
    std::size_t totalTasks = 0;
    std::size_t completedTasks = 0;
    std::size_t completedSections = 0;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PROGRESS_H
