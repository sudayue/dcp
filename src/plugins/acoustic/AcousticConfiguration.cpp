
#include "AcousticConfiguration.h"

#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "environment/EnvironmentReader.h"
#include "infra/config/YamlReader.h"

namespace dcp::plugin {
acoustic::AcousticDataCatalog ReadAcousticDataCatalog(const YamlReader& reader, const std::filesystem::path& configPath)
{
    const auto records = reader.Get<std::vector<std::map<std::string, std::string>>>("datasets");
    if (records.empty() || records.size() > 128) {
        throw std::invalid_argument("calculate必须配置1至128个只读数据集");
    }
    const std::set<std::string> allowed = {
        "dataset_id",        "path",           "layout",       "value_variable", "longitude_variable",
        "latitude_variable", "depth_variable", "time_variable"
    };
    std::vector<environment::DatasetSpec> datasets;
    environment::EnvironmentReader inspector;
    for (const auto& fields : records) {
        for (const auto& [name, value] : fields) {
            static_cast<void>(value);
            if (allowed.count(name) == 0) {
                throw std::invalid_argument("数据集配置含未知字段：" + name);
            }
        }
        const auto required = [&](const std::string& name) {
            const auto found = fields.find(name);
            if (found == fields.end() || found->second.empty()) {
                throw std::invalid_argument("数据集配置缺少非空字段：" + name);
            }
            return found->second;
        };
        const auto optional = [&](const std::string& name, const std::string& fallback) {
            const auto found = fields.find(name);
            return found == fields.end() ? fallback : found->second;
        };
        const auto layoutName = required("layout");
        auto layout = environment::DatasetLayout::kDirectSoundSpeed;
        if (layoutName == "GEBCO") {
            layout = environment::DatasetLayout::kGebco;
        } else if (layoutName != "DirectSoundSpeed") {
            throw std::invalid_argument("完整声学只支持DirectSoundSpeed和GEBCO数据集布局");
        }
        environment::DatasetSelection selection;
        selection.datasetId = required("dataset_id");
        auto path = std::filesystem::path(required("path"));
        if (path.is_relative()) {
            path = std::filesystem::absolute(configPath).parent_path() / path;
        }
        selection.path = path.lexically_normal().string();
        selection.valueVariable = optional("value_variable", "");
        selection.longitudeVariable = optional("longitude_variable", "lon");
        selection.latitudeVariable = optional("latitude_variable", "lat");
        selection.depthVariable = optional("depth_variable", "depth");
        selection.timeVariable = optional("time_variable", "time");
        auto spec = environment::MakeDatasetSpec(layout, std::move(selection));
        if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&spec)) {
            throw std::invalid_argument(failure->message);
        }
        auto dataset = std::get<environment::DatasetSpec>(std::move(spec));
        auto checked = inspector.Inspect(dataset);
        if (const auto* failure = std::get_if<environment::EnvironmentReadFailure>(&checked)) {
            throw std::invalid_argument("服务器数据集不可用：" + failure->message);
        }
        datasets.push_back(std::move(dataset));
    }
    return acoustic::AcousticDataCatalog(std::move(datasets));
}
}  // namespace dcp::plugin