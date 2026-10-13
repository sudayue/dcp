
#include "AcousticConfiguration.h"

#include <charconv>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "environment/Environment.h"
#include "infra/config/YamlReader.h"

namespace dcp::plugin {
acoustic_plugin::AcousticDataCatalog ReadAcousticDataCatalog(
    const YamlReader& reader, const std::filesystem::path& configPath
)
{
    const auto records = reader.Get<std::vector<std::map<std::string, std::string>>>("datasets");
    if (records.empty() || records.size() > 128) {
        throw std::invalid_argument("calculate必须配置1至128个只读数据集");
    }
    const std::set<std::string> allowed = {
        "dataset_id",     "path",          "layout",        "value_variable", "longitude_variable", "latitude_variable",
        "depth_variable", "time_variable", "resource_root", "calendar_month", "source_path"
    };
    std::vector<environment::DatasetSpec> datasets;
    std::vector<acoustic_plugin::NativeDatasetRegistration> nativeDatasets;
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
        environment::DatasetSelection selection;
        selection.datasetId = required("dataset_id");
        auto path = std::filesystem::path(required("path"));
        if (path.is_relative()) {
            path = std::filesystem::absolute(configPath).parent_path() / path;
        }
        selection.path = path.lexically_normal().string();
        if (layoutName == "GlobalSoundSpeed" || layoutName == "RegionalSoundSpeed" || layoutName == "GebcoElevation") {
            for (const auto* variable :
                 {"value_variable", "longitude_variable", "latitude_variable", "depth_variable", "time_variable"}) {
                if (fields.count(variable) != 0) {
                    throw std::invalid_argument("原格式布局使用固定变量，不允许覆盖：" + std::string(variable));
                }
            }
            acoustic_plugin::NativeDatasetRegistration dataset;
            dataset.selection = std::move(selection);
            dataset.sourcePath = optional("source_path", "");
            if (layoutName == "GebcoElevation") {
                dataset.kind = acoustic_plugin::NativeDatasetKind::kBathymetry;
                if (fields.count("calendar_month") != 0 || fields.count("resource_root") != 0) {
                    throw std::invalid_argument("GebcoElevation的月份和材料资源由声速登记确定");
                }
            } else {
                dataset.kind = acoustic_plugin::NativeDatasetKind::kGlobalSoundSpeed;
                if (layoutName == "RegionalSoundSpeed") {
                    dataset.kind = acoustic_plugin::NativeDatasetKind::kRegionalSoundSpeed;
                }
                auto resourceRoot = std::filesystem::path(required("resource_root"));
                if (resourceRoot.is_relative()) {
                    resourceRoot = std::filesystem::absolute(configPath).parent_path() / resourceRoot;
                }
                dataset.resources.resourceRoot = resourceRoot.lexically_normal().string();
                const auto monthText = required("calendar_month");
                const auto parsed = std::from_chars(
                    monthText.data(), monthText.data() + monthText.size(), dataset.resources.calendarMonth
                );
                if (parsed.ec != std::errc{} || parsed.ptr != monthText.data() + monthText.size() ||
                    dataset.resources.calendarMonth == 0 || dataset.resources.calendarMonth > 12) {
                    throw std::invalid_argument("calendar_month必须是1至12的月份，不是时间记录索引");
                }
            }
            nativeDatasets.push_back(std::move(dataset));
            continue;
        }
        if (fields.count("calendar_month") != 0 || fields.count("resource_root") != 0 ||
            fields.count("source_path") != 0) {
            throw std::invalid_argument("generic CF布局不使用原格式月份或材料资源目录");
        }
        auto layout = environment::DatasetLayout::kDirectSoundSpeed;
        if (layoutName == "GEBCO") {
            layout = environment::DatasetLayout::kGebco;
        } else if (layoutName != "DirectSoundSpeed") {
            throw std::invalid_argument("声学数据集布局不支持：" + layoutName);
        }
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
    return acoustic_plugin::AcousticDataCatalog(std::move(datasets), std::move(nativeDatasets));
}
}  // namespace dcp::plugin
