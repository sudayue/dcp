
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "acoustic/Acoustic.h"
#include "environment/Environment.h"

namespace dcp::acoustic {
namespace {
double InterpolateObservation(const SoundSpeedObservation& observation, double depth)
{
    if (depth <= observation.depth.front()) {
        return observation.speed.front();
    }
    if (depth >= observation.depth.back()) {
        return observation.speed.back();
    }
    const auto upper = std::lower_bound(observation.depth.begin(), observation.depth.end(), depth);
    const auto high = static_cast<std::size_t>(upper - observation.depth.begin());
    const auto low = high - 1;
    const double ratio = (depth - observation.depth[low]) / (observation.depth[high] - observation.depth[low]);
    return observation.speed[low] * (1.0 - ratio) + observation.speed[high] * ratio;
}
}  // namespace

std::optional<PreparationFailure> ApplySoundSpeedObservation(
    environment::SoundSpeedSection& section, const SoundSpeedObservation& observation
)
{
    const auto depths = section.depth.size();
    const auto columns = std::max<std::size_t>(1, section.range.size());
    if (depths == 0 || depths > 65536 || columns > 65536 || section.speed.size() != depths * columns ||
        observation.depth.empty() || observation.depth.size() > 65536 ||
        observation.depth.size() != observation.speed.size() || !std::isfinite(observation.rangeScale) ||
        observation.rangeScale <= 0.0 || !std::isfinite(observation.beta)) {
        return PreparationFailure{PreparationCode::kInvalidInput, "观测修正的维度、范围或幅度无效"};
    }
    for (std::size_t index = 0; index < observation.depth.size(); ++index) {
        if (!std::isfinite(observation.depth[index]) || observation.depth[index] < 0.0 ||
            !std::isfinite(observation.speed[index]) || observation.speed[index] <= 0.0 ||
            observation.speed[index] > 20000.0 ||
            (index > 0 && observation.depth[index] <= observation.depth[index - 1])) {
            return PreparationFailure{PreparationCode::kInvalidInput, "观测深度或声速无效"};
        }
    }
    if (observation.depth.back() < section.depth.front()) {
        return PreparationFailure{PreparationCode::kInvalidInput, "观测与历史深度没有重叠"};
    }
    for (std::size_t column = 0; column < columns; ++column) {
        std::vector<double> delta(depths, std::numeric_limits<double>::quiet_NaN());
        std::size_t lastObserved = 0;
        for (std::size_t depth = 0; depth < depths; ++depth) {
            if (section.depth[depth] <= observation.depth.back()) {
                delta[depth] =
                    InterpolateObservation(observation, section.depth[depth]) - section.speed[depth * columns + column];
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
        if (!section.range.empty()) {
            range = section.range[column];
        }
        const double ratio = range / observation.rangeScale;
        const double weight = std::exp(-ratio * ratio);
        for (std::size_t depth = 0; depth < depths; ++depth) {
            double kernel = smoothed[depth];
            if (depth > lastObserved) {
                kernel =
                    smoothed[lastObserved] * std::exp(-(section.depth[depth] - section.depth[lastObserved]) / 200.0);
            }
            auto& speed = section.speed[depth * columns + column];
            speed += observation.beta * weight * kernel;
            if (!std::isfinite(speed) || speed <= 0.0 || speed > 20000.0) {
                return PreparationFailure{PreparationCode::kInvalidInput, "观测修正产生无效声速"};
            }
        }
    }
    return std::nullopt;
}
}  // namespace dcp::acoustic
