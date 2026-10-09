#ifndef DCP_ACOUSTIC_ACOUSTIC_DATA_CATALOG_H
#define DCP_ACOUSTIC_ACOUSTIC_DATA_CATALOG_H

#include <map>
#include <string>
#include <variant>
#include <vector>

#include "PreparationTypes.h"
#include "acoustic/Contract/CalculationRequest.h"
#include "environment/DatasetSpec.h"

namespace dcp::acoustic {
/** @brief 服务器只读数据规格登记；请求只能通过ID/timeIndex选择，不改变路径、布局或变量。 */
class AcousticDataCatalog final
{
public:
    explicit AcousticDataCatalog(std::vector<environment::DatasetSpec> datasets);
    std::variant<EnvironmentOptions, PreparationFailure> Resolve(const CalculationRequest& request) const;

private:
    std::map<std::string, environment::DatasetSpec> m_datasets;
};
}  // namespace dcp::acoustic
#endif
