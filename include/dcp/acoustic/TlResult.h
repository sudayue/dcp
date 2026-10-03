#ifndef DCP_ACOUSTIC_TL_RESULT_H
#define DCP_ACOUSTIC_TL_RESULT_H

#include <string>
#include <vector>

#include "EnvironmentOptions.h"
#include "SolverParameters.h"
#include "TlRequest.h"

namespace dcp::acoustic {
struct ImplementationInfo
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};
/** @brief 自有断面结果。tlDb 为深度主序，不同断面可以有不同深度轴。
 * @note minTlDb 是真实最小值；displayMinTlDb 是原显示范围阈值，两者不得混用。
 * effectiveParameters 按单源或发射/接收角色顺序记录；配对来源必须一致。
 */
struct TlSection
{
    double bearingDeg = 0.0;
    double frequencyHz = 0.0;
    std::vector<double> sourceDepthsM;
    std::vector<double> rangeM;
    std::vector<double> depthM;
    std::vector<double> tlDb;
    double minTlDb = 0.0;
    double displayMinTlDb = 0.0;
    std::vector<SolverParameters> effectiveParameters;
    std::vector<DataSourceRecord> provenance;
    std::string preparationRule;
    /** @brief 本断面成功计算中的实际修正与参数调整；配对角色共享环境告警。 */
    std::vector<std::string> warnings;
};
/** @brief 仅全部必需任务成功且汇总校验通过时返回；数组生命周期不依赖客户端。 */
struct TlResult
{
    std::string calculationId;
    CalculationMode mode = CalculationMode::kSingle;
    ImplementationInfo implementation;
    std::vector<TlSection> sections;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_RESULT_H
