
#include "AcousticDataCatalog.h"

#include <charconv>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <utility>

#include "request/AcousticInput.h"

namespace dcp::acoustic_plugin {
using acoustic::PreparationCode;
using acoustic::PreparationFailure;

AcousticDataCatalog::AcousticDataCatalog(
    std::vector<environment::DatasetSpec> datasets, std::vector<NativeDatasetRegistration> nativeDatasets
)
{
    if ((datasets.empty() && nativeDatasets.empty()) || datasets.size() + nativeDatasets.size() > 128) {
        throw std::invalid_argument("声学数据集登记为空或超限");
    }
    for (auto& dataset : nativeDatasets) {
        const auto id = dataset.selection.datasetId;
        const auto installPath = std::filesystem::path(dataset.selection.path).lexically_normal().string();
        const auto sourcePath = std::filesystem::path(dataset.sourcePath).lexically_normal().string();
        const auto registerPath = [&](const std::string& path) {
            if (path.empty()) {
                return;
            }
            const auto [entry, inserted] = m_sourcePaths.emplace(path, id);
            if (!inserted && entry->second != id) {
                throw std::invalid_argument("原数据源路径映射冲突：" + path);
            }
        };
        registerPath(installPath);
        registerPath(sourcePath);
        if (id.empty() || id.size() > 128 || dataset.selection.path.empty() || dataset.selection.timeIndex != 0 ||
            (dataset.kind != NativeDatasetKind::kBathymetry &&
             (dataset.resources.resourceRoot.empty() || dataset.resources.calendarMonth == 0 ||
              dataset.resources.calendarMonth > 12)) ||
            !m_datasets.emplace(id, std::move(dataset)).second) {
            throw std::invalid_argument("原格式数据集ID重复、路径、月份或资源目录无效");
        }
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
    if (sound == m_datasets.end() || bottom == m_datasets.end()) {
        return PreparationFailure{PreparationCode::kInvalidInput, "所选声速/地形数据集没有对应只读登记"};
    }
    EnvironmentOptions options;
    if (const auto* soundSpec = std::get_if<environment::DatasetSpec>(&sound->second)) {
        const auto* bottomSpec = std::get_if<environment::DatasetSpec>(&bottom->second);
        if (!bottomSpec || soundSpec->layout != environment::DatasetLayout::kDirectSoundSpeed ||
            bottomSpec->layout != environment::DatasetLayout::kGebco) {
            return PreparationFailure{PreparationCode::kInvalidInput, "generic声速和地形必须选择同类登记"};
        }
        options.soundSpeed = soundSpec->selection;
        options.soundSpeed.timeIndex = request.soundSpeed.timeIndex;
        options.bathymetry = bottomSpec->selection;
        options.bathymetry.timeIndex = request.bathymetry.timeIndex;
    } else {
        const auto& soundNative = std::get<NativeDatasetRegistration>(sound->second);
        const auto* bottomNative = std::get_if<NativeDatasetRegistration>(&bottom->second);
        if (soundNative.kind == NativeDatasetKind::kBathymetry || !bottomNative ||
            bottomNative->kind != NativeDatasetKind::kBathymetry || request.soundSpeed.timeIndex != 0 ||
            request.bathymetry.timeIndex != 0) {
            return PreparationFailure{PreparationCode::kInvalidInput, "原格式声速/地形登记不匹配或时间记录索引非零"};
        }
        options.soundSpeed = soundNative.selection;
        options.bathymetry = bottomNative->selection;
        options.nativeResources = soundNative.resources;
        options.nativeResources->soundSpeedLayout = environment::SoundSpeedLayout::kGlobalDepthLatLon;
        if (soundNative.kind == NativeDatasetKind::kRegionalSoundSpeed) {
            options.nativeResources->soundSpeedLayout = environment::SoundSpeedLayout::kRegionalDepthLatLon;
        }
    }
    options.bottomRange = request.bottomRange;
    options.bottomMaterials = request.bottomMaterials;
    options.observation = request.observation;
    return options;
}
std::variant<EnvironmentOptions, PreparationFailure> AcousticDataCatalog::Resolve(const AcousticSourceFiles& files
) const
{
    const auto mapped = [&](const std::string& path) -> const NativeDatasetRegistration* {
        const auto found = m_sourcePaths.find(std::filesystem::path(path).lexically_normal().string());
        if (found == m_sourcePaths.end()) {
            return nullptr;
        }
        return std::get_if<NativeDatasetRegistration>(&m_datasets.at(found->second));
    };
    const auto* sound = mapped(files.soundSpeedFilePath);
    const auto* bottom = mapped(files.bathymetryFilePath);
    std::optional<NativeDatasetRegistration> monthly;
    if (!sound) {
        const auto name = std::filesystem::path(files.soundSpeedFilePath).filename().string();
        std::size_t month = 0;
        if (name.size() > 6 && name.rfind("sp_", 0) == 0 && name.substr(name.size() - 3) == ".nc") {
            const auto text = name.substr(3, name.size() - 6);
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), month);
            if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && month > 0 && month <= 12) {
                for (const auto& [id, record] : m_datasets) {
                    static_cast<void>(id);
                    const auto* native = std::get_if<NativeDatasetRegistration>(&record);
                    if (!native || native->kind == NativeDatasetKind::kBathymetry) {
                        continue;
                    }
                    if (monthly && monthly->resources.resourceRoot != native->resources.resourceRoot) {
                        return PreparationFailure{PreparationCode::kInvalidInput, "未映射全球月度选择对应多个Data家族"};
                    }
                    monthly = *native;
                }
                if (monthly) {
                    monthly->kind = NativeDatasetKind::kGlobalSoundSpeed;
                    monthly->selection.path = (std::filesystem::path(monthly->resources.resourceRoot) / name).string();
                    monthly->resources.calendarMonth = month;
                    sound = &monthly.value();
                }
            }
        }
    }
    if (!bottom && !std::filesystem::path(files.bathymetryFilePath).has_parent_path()) {
        // 只有服务器已登记的实际地形文件名才是已支持选择，保持其固定原NC_SHORT布局。
        const auto name = std::filesystem::path(files.bathymetryFilePath).filename();
        for (const auto& [id, record] : m_datasets) {
            static_cast<void>(id);
            const auto* native = std::get_if<NativeDatasetRegistration>(&record);
            if (!native || native->kind != NativeDatasetKind::kBathymetry ||
                std::filesystem::path(native->selection.path).filename() != name) {
                continue;
            }
            if (bottom) {
                return PreparationFailure{PreparationCode::kInvalidInput, "未映射地形选择有多个实际文件"};
            }
            bottom = native;
        }
    }
    if (!sound || sound->kind == NativeDatasetKind::kBathymetry || !bottom ||
        bottom->kind != NativeDatasetKind::kBathymetry) {
        return PreparationFailure{PreparationCode::kInvalidInput, "原声速或地形选择没有明确的服务器来源登记"};
    }
    EnvironmentOptions options;
    options.soundSpeed = sound->selection;
    options.bathymetry = bottom->selection;
    auto resources = sound->resources;
    // 原查询和三材料月份来自原选择身份；安装别名改名不能改变月份，raw argv calMonth不参与此处。
    const auto originalName = std::filesystem::path(files.soundSpeedFilePath).filename().string();
    std::string monthText;
    if (sound->kind == NativeDatasetKind::kGlobalSoundSpeed && originalName.size() > 6 &&
        originalName.rfind("sp_", 0) == 0 && originalName.substr(originalName.size() - 3) == ".nc") {
        monthText = originalName.substr(3, originalName.size() - 6);
    } else if (sound->kind == NativeDatasetKind::kRegionalSoundSpeed && originalName.size() >= 6) {
        monthText = originalName.substr(4, 2);
    }
    if (!monthText.empty()) {
        std::size_t sourceMonth = 0;
        const auto parsed = std::from_chars(monthText.data(), monthText.data() + monthText.size(), sourceMonth);
        if (parsed.ec == std::errc{} && parsed.ptr == monthText.data() + monthText.size() && sourceMonth > 0 &&
            sourceMonth <= 12) {
            resources.calendarMonth = sourceMonth;
        }
    }
    resources.soundSpeedLayout = environment::SoundSpeedLayout::kGlobalDepthLatLon;
    if (sound->kind == NativeDatasetKind::kRegionalSoundSpeed) {
        resources.soundSpeedLayout = environment::SoundSpeedLayout::kRegionalDepthLatLon;
    }
    options.nativeResources = std::move(resources);
    return options;
}
}  // namespace dcp::acoustic_plugin
