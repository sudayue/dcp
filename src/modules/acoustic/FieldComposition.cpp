
#include "FieldComposition.h"

#include <algorithm>
#include <utility>

#include "InputContract.h"

namespace dcp::acoustic {
namespace {
bool SameProvenance(const std::vector<DataSourceRecord>& first, const std::vector<DataSourceRecord>& second)
{
    return first.size() == second.size() &&
           std::equal(first.begin(), first.end(), second.begin(), [](const auto& a, const auto& b) {
               return a.datasetId == b.datasetId && a.quantity == b.quantity && a.fingerprint == b.fingerprint &&
                      a.timeIndex == b.timeIndex && a.observationsApplied == b.observationsApplied;
           });
}
bool SameArray(const VerticalArrayParameters& first, const VerticalArrayParameters& second)
{
    return first.enabled == second.enabled && first.elementCount == second.elementCount &&
           first.elementSpacingM == second.elementSpacingM && first.elementDepthsM == second.elementDepthsM &&
           first.steeringAngleDeg == second.steeringAngleDeg && first.normalizePower == second.normalizePower &&
           first.phaseSign == second.phaseSign;
}
}  // namespace

std::optional<ResultFailure> CheckSectionResult(const SectionOutput& result, const SectionResultContract& expected)
{
    const auto fail = [](const char* message) { return ResultFailure{message}; };
    if (result.frequencyHz != expected.frequencyHz || result.sourceDepthM != expected.sourceDepthM ||
        !SameProvenance(result.preparation.provenance, expected.preparation.provenance) ||
        result.preparation.preparationRule != expected.preparation.preparationRule ||
        result.preparation.warnings != expected.preparation.warnings) {
        return fail("声场结果的频率、源深度或准备记录不一致");
    }
    if (result.field.tlDb.size() != expected.grid.rangeCount * expected.grid.depthCount ||
        !InputContract::MatchesAxis(
            result.field.rangeM, expected.grid.startRangeM, expected.grid.endRangeM, expected.grid.rangeCount
        ) ||
        !InputContract::MatchesAxis(
            result.field.depthM, expected.grid.startDepthM, expected.grid.endDepthM, expected.grid.depthCount
        )) {
        return fail("声场结果实际网格与请求合同不一致");
    }
    const auto& actual = result.field.effectiveParameters;
    const auto& requested = expected.effectiveParameters;
    if (actual.fieldMode != requested.fieldMode || actual.beamType != requested.beamType ||
        actual.beamWidth != requested.beamWidth || actual.beamCurvature != requested.beamCurvature ||
        actual.beamShift != requested.beamShift || actual.absorptionModel != requested.absorptionModel ||
        actual.bottomBoundary != requested.bottomBoundary || actual.surfaceBoundary != requested.surfaceBoundary ||
        actual.soundSpeedInterpolation != requested.soundSpeedInterpolation || actual.rayCount != requested.rayCount ||
        actual.stepM != requested.stepM || actual.minLaunchAngleDeg != requested.minLaunchAngleDeg ||
        actual.maxLaunchAngleDeg != requested.maxLaunchAngleDeg || actual.boxRangeM != requested.boxRangeM ||
        actual.boxDepthM != requested.boxDepthM || !SameArray(actual.verticalArray, requested.verticalArray)) {
        return fail("声场结果有效参数与固定求解合同不一致");
    }
    return std::nullopt;
}

TlSection ComposeSection(double bearingDeg, SectionOutput result)
{
    TlSection output;
    output.bearingDeg = bearingDeg;
    output.frequencyHz = result.frequencyHz;
    output.sourceDepthsM = {result.sourceDepthM};
    output.rangeM = std::move(result.field.rangeM);
    output.depthM = std::move(result.field.depthM);
    output.tlDb = std::move(result.field.tlDb);
    output.minTlDb = result.field.minTlDb;
    output.displayMinTlDb = result.field.displayMinTlDb;
    output.effectiveParameters.push_back(std::move(result.field.effectiveParameters));
    output.provenance = std::move(result.preparation.provenance);
    output.preparationRule = std::move(result.preparation.preparationRule);
    output.warnings = std::move(result.preparation.warnings);
    return output;
}

std::variant<TlSection, ResultFailure> ComposeSection(double bearingDeg, SectionOutput transmit, SectionOutput receive)
{
    auto result = ComposeSection(bearingDeg, std::move(transmit));
    if (result.tlDb.empty() || result.rangeM != receive.field.rangeM || result.depthM != receive.field.depthM ||
        result.tlDb.size() != receive.field.tlDb.size() || result.frequencyHz != receive.frequencyHz ||
        !SameProvenance(result.provenance, receive.preparation.provenance) ||
        result.preparationRule != receive.preparation.preparationRule ||
        result.warnings != receive.preparation.warnings) {
        return ResultFailure{"配对结果的实际坐标、来源或物理输入不同"};
    }
    for (std::size_t cell = 0; cell < result.tlDb.size(); ++cell) {
        result.tlDb[cell] = (result.tlDb[cell] + receive.field.tlDb[cell]) / 2.0;
    }
    result.minTlDb = *std::min_element(result.tlDb.begin(), result.tlDb.end());
    result.displayMinTlDb = (result.displayMinTlDb + receive.field.displayMinTlDb) / 2.0;
    result.sourceDepthsM.push_back(receive.sourceDepthM);
    result.effectiveParameters.push_back(std::move(receive.field.effectiveParameters));
    return result;
}
}  // namespace dcp::acoustic
