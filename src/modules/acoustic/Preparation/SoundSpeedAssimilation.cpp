#include "SoundSpeedAssimilation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace dcp::acoustic {
namespace {
double InterpolateObservation(const SoundSpeedObservation& observation, double depth)
{
    if (depth <= observation.depthM.front()) {
        return observation.speedMps.front();
    }
    if (depth >= observation.depthM.back()) {
        return observation.speedMps.back();
    }
    const auto upper = std::lower_bound(observation.depthM.begin(), observation.depthM.end(), depth);
    const auto high = static_cast<std::size_t>(upper - observation.depthM.begin());
    const auto low = high - 1;
    const double ratio = (depth - observation.depthM[low]) / (observation.depthM[high] - observation.depthM[low]);
    return observation.speedMps[low] * (1.0 - ratio) + observation.speedMps[high] * ratio;
}
}  // namespace

std::optional<PreparationFailure> ApplySoundSpeedObservation(environment::SoundSpeedSection& section,
                                                             const SoundSpeedObservation& observation)
{
    const auto depths = section.depthM.size();
    const auto columns = std::max<std::size_t>(1, section.rangeM.size());
    if (depths == 0 || depths > 65536 || columns > 65536 || section.speedMps.size() != depths * columns ||
        observation.depthM.empty() || observation.depthM.size() > 65536 ||
        observation.depthM.size() != observation.speedMps.size() || !std::isfinite(observation.rangeScaleM) ||
        observation.rangeScaleM <= 0.0 || !std::isfinite(observation.beta)) {
        return PreparationFailure{PreparationCode::kInvalidInput, "观测修正的维度、范围或幅度无效"};
    }
    for (std::size_t index = 0; index < observation.depthM.size(); ++index) {
        if (!std::isfinite(observation.depthM[index]) || observation.depthM[index] < 0.0 ||
            !std::isfinite(observation.speedMps[index]) || observation.speedMps[index] <= 0.0 ||
            observation.speedMps[index] > 20000.0 ||
            (index > 0 && observation.depthM[index] <= observation.depthM[index - 1])) {
            return PreparationFailure{PreparationCode::kInvalidInput, "观测深度或声速无效"};
        }
    }
    if (observation.depthM.back() < section.depthM.front()) {
        return PreparationFailure{PreparationCode::kInvalidInput, "观测与历史深度没有重叠"};
    }
    for (std::size_t column = 0; column < columns; ++column) {
        std::vector<double> delta(depths, std::numeric_limits<double>::quiet_NaN());
        std::size_t lastObserved = 0;
        for (std::size_t depth = 0; depth < depths; ++depth) {
            if (section.depthM[depth] <= observation.depthM.back()) {
                delta[depth] = InterpolateObservation(observation, section.depthM[depth]) -
                               section.speedMps[depth * columns + column];
                lastObserved = depth;
            }
        }
        std::vector<double> smoothed(depths, 0.0);
        for (std::size_t depth = 0; depth < depths; ++depth) {
            const auto low = depth > 2 ? depth - 2 : 0;
            const auto high = std::min(depths - 1, depth + 2);
            double sum = 0.0;
            std::size_t count = 0;
            for (std::size_t index = low; index <= high; ++index) {
                if (!std::isnan(delta[index])) {
                    sum += delta[index];
                    ++count;
                }
            }
            if (count > 0) {
                smoothed[depth] = sum / static_cast<double>(count);
            }
        }
        double range = 0.0;
        if (!section.rangeM.empty()) {
            range = section.rangeM[column];
        }
        const double ratio = range / observation.rangeScaleM;
        const double weight = std::exp(-ratio * ratio);
        for (std::size_t depth = 0; depth < depths; ++depth) {
            double kernel = smoothed[depth];
            if (depth > lastObserved) {
                kernel =
                    smoothed[lastObserved] * std::exp(-(section.depthM[depth] - section.depthM[lastObserved]) / 200.0);
            }
            auto& speed = section.speedMps[depth * columns + column];
            speed += observation.beta * weight * kernel;
            if (!std::isfinite(speed) || speed <= 0.0 || speed > 20000.0) {
                return PreparationFailure{PreparationCode::kInvalidInput, "观测修正产生无效声速"};
            }
        }
    }
    return std::nullopt;
}
}  // namespace dcp::acoustic
