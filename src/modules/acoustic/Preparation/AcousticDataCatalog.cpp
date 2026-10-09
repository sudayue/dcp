
#include "AcousticDataCatalog.h"

#include <stdexcept>
#include <utility>

namespace dcp::acoustic {
AcousticDataCatalog::AcousticDataCatalog(std::vector<environment::DatasetSpec> datasets)
{
    if (datasets.empty() || datasets.size() > 128) {
        throw std::invalid_argument("声学数据集登记为空或超限");
    }
    for (auto& dataset : datasets) {
        const auto id = dataset.selection.datasetId;
        if (id.empty() || id.size() > 128 || dataset.selection.path.empty() ||
            (dataset.layout != environment::DatasetLayout::kDirectSoundSpeed &&
             dataset.layout != environment::DatasetLayout::kGebco) ||
            !m_datasets.emplace(id, std::move(dataset)).second) {
            throw std::invalid_argument("声学数据集ID重复、路径为空或布局不支持");
        }
    }
}
std::variant<EnvironmentOptions, PreparationFailure> AcousticDataCatalog::Resolve(const CalculationRequest& request
) const
{
    const auto sound = m_datasets.find(request.soundSpeed.datasetId);
    const auto bottom = m_datasets.find(request.bathymetry.datasetId);
    if (sound == m_datasets.end() || bottom == m_datasets.end() ||
        sound->second.layout != environment::DatasetLayout::kDirectSoundSpeed ||
        bottom->second.layout != environment::DatasetLayout::kGebco) {
        return PreparationFailure{PreparationCode::kInvalidInput, "所选声速/地形数据集没有对应只读登记"};
    }
    EnvironmentOptions options;
    options.soundSpeed = sound->second.selection;
    options.soundSpeed.timeIndex = request.soundSpeed.timeIndex;
    options.bathymetry = bottom->second.selection;
    options.bathymetry.timeIndex = request.bathymetry.timeIndex;
    options.bottomRangeM = request.bottomRangeM;
    options.bottomMaterials = request.bottomMaterials;
    options.observation = request.observation;
    return options;
}
AcousticDataSnapshot::AcousticDataSnapshot(
    environment::DatasetSpec sound, environment::DatasetSpec bottom, environment::DatasetInfo soundInfo,
    std::string bottomFingerprint
)
    : m_sound(std::move(sound))
    , m_bottom(std::move(bottom))
    , m_soundInfo(std::move(soundInfo))
    , m_bottomFingerprint(std::move(bottomFingerprint))
{
}
std::variant<AcousticDataSnapshot, PreparationFailure> AcousticDataSnapshot::Freeze(
    environment::EnvironmentReader& reader, const EnvironmentOptions& options
)
{
    auto sound = environment::MakeDatasetSpec(environment::DatasetLayout::kDirectSoundSpeed, options.soundSpeed);
    auto bottom = environment::MakeDatasetSpec(environment::DatasetLayout::kGebco, options.bathymetry);
    if (auto* failure = std::get_if<environment::EnvironmentReadFailure>(&sound)) {
        return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
    }
    if (auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bottom)) {
        return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
    }
    auto soundSpec = std::get<environment::DatasetSpec>(std::move(sound));
    auto bottomSpec = std::get<environment::DatasetSpec>(std::move(bottom));
    auto soundInfo = reader.Inspect(soundSpec);
    auto bottomInfo = reader.Inspect(bottomSpec);
    if (auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundInfo)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    if (auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bottomInfo)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    return AcousticDataSnapshot(
        std::move(soundSpec), std::move(bottomSpec), std::get<environment::DatasetInfo>(std::move(soundInfo)),
        std::get<environment::DatasetInfo>(bottomInfo).fingerprint
    );
}
std::optional<PreparationFailure> AcousticDataSnapshot::Verify(environment::EnvironmentReader& reader) const
{
    auto soundInfo = reader.Inspect(m_sound);
    auto bottomInfo = reader.Inspect(m_bottom);
    if (auto* failure = std::get_if<environment::EnvironmentReadFailure>(&soundInfo)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    if (auto* failure = std::get_if<environment::EnvironmentReadFailure>(&bottomInfo)) {
        return PreparationFailure{PreparationCode::kDataError, failure->message};
    }
    if (std::get<environment::DatasetInfo>(soundInfo).fingerprint != m_soundInfo.fingerprint ||
        std::get<environment::DatasetInfo>(bottomInfo).fingerprint != m_bottomFingerprint) {
        return PreparationFailure{PreparationCode::kDataError, "计算期间数据文件身份变化，整次声学计算失败"};
    }
    return std::nullopt;
}
}  // namespace dcp::acoustic