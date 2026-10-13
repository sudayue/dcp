#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_DATA_CATALOG_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_DATA_CATALOG_H

#include <map>
#include <string>
#include <variant>
#include <vector>

#include "acoustic/AcousticTypes.h"
#include "environment/Environment.h"
#include "request/CalculationRequest.h"

namespace dcp::acoustic_plugin {
enum class NativeDatasetKind
{
    kGlobalSoundSpeed,
    kRegionalSoundSpeed,
    kBathymetry
};
/** @brief 原格式服务器登记，变量与布局由 environment 原读取合同确定。 */
struct NativeDatasetRegistration
{
    environment::DatasetSelection selection;
    std::string sourcePath;  ///< 显式原部署选择身份；为空时只接受实际path，不由变量可读性猜测来源。
    NativeDatasetKind kind = NativeDatasetKind::kGlobalSoundSpeed;
    NativeResourceOptions resources;
};
struct AcousticSourceFiles;
/** @brief 服务器只读数据规格登记；请求只能通过ID/timeIndex选择，不改变路径、布局或变量。 */
class AcousticDataCatalog final
{
public:
    explicit AcousticDataCatalog(
        std::vector<environment::DatasetSpec> datasets, std::vector<NativeDatasetRegistration> nativeDatasets = {}
    );
    std::variant<EnvironmentOptions, acoustic::PreparationFailure> Resolve(const CalculationRequest& request) const;
    /** @brief 原计划按精确路径身份或已登记全球月度家族选择，不要求新增datasetId/材料。 */
    std::variant<EnvironmentOptions, acoustic::PreparationFailure> Resolve(const AcousticSourceFiles& files) const;

private:
    std::map<std::string, std::variant<environment::DatasetSpec, NativeDatasetRegistration>> m_datasets;
    std::map<std::string, std::string> m_sourcePaths;
};
}  // namespace dcp::acoustic_plugin
#endif
