#ifndef DCP_ACOUSTIC_ACOUSTIC_RESULT_TYPES_H
#define DCP_ACOUSTIC_ACOUSTIC_RESULT_TYPES_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "AcousticValueTypes.h"

namespace dcp::acoustic {
/** @brief 业务断面键；两个从零开始的索引均须明确存在，重复方位保留各自方向索引。 */
struct SectionKey
{
    std::optional<std::uint64_t> caseIndex;
    std::optional<std::uint64_t> directionIndex;
    SourceRole role = SourceRole::kSingle;

    /** @brief 比较完整业务身份，索引缺失与显式零值不同。 */
    bool operator==(const SectionKey& other) const
    {
        return caseIndex == other.caseIndex && directionIndex == other.directionIndex && role == other.role;
    }
    bool operator!=(const SectionKey& other) const { return !(*this == other); }
};
/** @brief WGS84 经纬度，单位为度；缺失与显式零值不同。 */
struct Position
{
    std::optional<double> longitude;
    std::optional<double> latitude;
};
/** @brief 仅表达是否产生业务声场，不表达 Job 或任务的执行、取消与退出状态。 */
enum class CaseOutcome
{
    kCalculated,
    kNotCalculated
};
/** @brief 裁剪前角色摘要；本地填充场不伪造 effectiveSolver，不重复拥有原角色矩阵。 */
struct SourceSummary
{
    SourceRole role = SourceRole::kSingle;
    Source source;
    std::optional<SolverSettings> effectiveSolver;
    ReceiverGrid originalGrid;
    FieldStatistics originalStatistics;
};
/** @brief 保留原方向值、顺序和独立索引；field 为交付矩阵，sources 只记录裁剪前角色摘要。 */
struct DirectionResult
{
    std::optional<std::uint64_t> index;
    double direction = 0.0;
    FieldResult field;
    std::vector<SourceSummary> sources;
    PreparationRecord preparation;
};
/** @brief 工况有效参数回显；频率为 Hz、深度为米，calType/acType 保留原编号及 presence。 */
struct CaseParameters
{
    Position position;
    double frequency = 0.0;
    double sonarDepth = 0.0;
    double targetDepth = 0.0;
    std::optional<std::int32_t> calType;
    std::optional<std::int32_t> acType;
};
/** @brief 一个完整工况的有序方向结果；本地无传播填充仍为 kCalculated。 */
struct CaseResult
{
    std::optional<std::uint64_t> index;
    CaseParameters parameters;
    CaseOutcome outcome = CaseOutcome::kNotCalculated;
    std::vector<DirectionResult> directions;
};
/** @brief 实际执行采用的逻辑实现，只作结果回显，不参与路由或授权。 */
struct Implementation
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};
/** @brief 从真实公共回执生成的只读记录；本地填充及未计算分支不生成此记录。 */
struct ExecutionRecord
{
    SectionKey key;
    Implementation implementation;
    std::string operation;
    std::string pluginInstanceId;
};
/** @brief 仅完整成功时交付的自有工况结果；calculationId 为正式根任务身份。 */
struct CalculationResult
{
    std::string calculationId;
    std::vector<CaseResult> cases;
    std::vector<ExecutionRecord> executions;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_RESULT_TYPES_H