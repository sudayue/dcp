#ifndef DCP_ACOUSTIC_ACOUSTIC_DATA_CATALOG_H
#define DCP_ACOUSTIC_ACOUSTIC_DATA_CATALOG_H

#include <map>
#include <string>
#include <variant>
#include <vector>

#include "PreparationTypes.h"
#include "acoustic/Contract/CalculationRequest.h"
#include "environment/EnvironmentReader.h"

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
/** @brief 本计算冻结两份初始文件身份；不声称属性指纹是文件内容SHA-256。 */
class AcousticDataSnapshot final
{
public:
    static std::variant<AcousticDataSnapshot, PreparationFailure> Freeze(
        environment::EnvironmentReader& reader, const EnvironmentOptions& options
    );
    std::optional<PreparationFailure> Verify(environment::EnvironmentReader& reader) const;
    const environment::DatasetInfo& SoundSpeedInfo() const { return m_soundInfo; }

private:
    AcousticDataSnapshot(
        environment::DatasetSpec sound, environment::DatasetSpec bottom, environment::DatasetInfo soundInfo,
        std::string bottomFingerprint
    );
    environment::DatasetSpec m_sound;
    environment::DatasetSpec m_bottom;
    environment::DatasetInfo m_soundInfo;
    std::string m_bottomFingerprint;
};
}  // namespace dcp::acoustic
#endif