#include "ResultAssembler.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "acoustic/InputContract.h"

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
TlSection PublicSection(SectionResultMessage result)
{
    TlSection output;
    output.bearingDeg = result.identity.bearingDeg;
    output.frequencyHz = result.frequencyHz;
    output.sourceDepthsM = {result.sourceDepthM};
    output.rangeM = std::move(result.field.rangeM);
    output.depthM = std::move(result.field.depthM);
    output.tlDb = std::move(result.field.tlDb);
    output.minTlDb = result.field.minTlDb;
    output.displayMinTlDb = result.field.displayMinTlDb;
    output.effectiveParameters = {std::move(result.field.effectiveParameters)};
    output.provenance = std::move(result.preparation.provenance);
    output.preparationRule = std::move(result.preparation.preparationRule);
    output.warnings = std::move(result.preparation.warnings);
    return output;
}
}  // namespace

std::optional<CalculationError> ValidateSectionResult(
    const SectionResultMessage& result, const ExpectedSection& expected
)
{
    const auto fail = [](const char* message) { return CalculationError{CalculationErrorCode::kProtocol, message}; };
    if (result.identity.calculationId != expected.calculationId || result.identity.taskId != expected.taskId ||
        result.identity.sectionIndex != expected.sectionIndex || result.identity.sourceRole != expected.sourceRole ||
        result.identity.bearingDeg != expected.bearingDeg || result.frequencyHz != expected.frequencyHz ||
        result.sourceDepthM != expected.sourceDepthM ||
        !SameProvenance(result.preparation.provenance, expected.provenance) ||
        result.preparation.preparationRule != expected.preparationRule ||
        result.preparation.warnings != expected.warnings) {
        return fail("声场结果的任务、角色、物理输入或来源关联不一致");
    }
    if (!InputContract::MatchesAxis(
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

std::variant<TlResult, CalculationError> AssembleResults(
    std::string calculationId, CalculationMode mode, ImplementationInfo implementation,
    std::vector<SectionResultMessage> results, std::size_t sectionCount
)
{
    const bool single = mode == CalculationMode::kSingle;
    if (sectionCount == 0 || sectionCount > 64 || results.size() != sectionCount * (single ? 1 : 2)) {
        return CalculationError{CalculationErrorCode::kProtocol, "声场结果数量不完整"};
    }
    std::vector<std::optional<SectionResultMessage>> first(sectionCount);
    std::vector<std::optional<SectionResultMessage>> second(sectionCount);
    for (auto& result : results) {
        if (result.field.rangeM.empty() || result.field.depthM.empty() || result.field.tlDb.empty() ||
            result.field.tlDb.size() != result.field.rangeM.size() * result.field.depthM.size()) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总结果的网格或数据维度无效"};
        }
        if (result.identity.calculationId != calculationId || result.identity.sectionIndex >= sectionCount ||
            (single && result.identity.sourceRole != SourceRole::kSingle) ||
            (!single && result.identity.sourceRole != SourceRole::kTransmit &&
             result.identity.sourceRole != SourceRole::kReceive)) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总结果的关联或声源角色无效"};
        }
        auto& slot = result.identity.sourceRole == SourceRole::kReceive ? second[result.identity.sectionIndex]
                                                                        : first[result.identity.sectionIndex];
        if (slot) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总遇到重复声源角色"};
        }
        slot = std::move(result);
    }
    TlResult output;
    output.calculationId = std::move(calculationId);
    output.mode = mode;
    output.implementation = std::move(implementation);
    output.sections.reserve(sectionCount);
    for (std::size_t index = 0; index < sectionCount; ++index) {
        auto& transmit = first[index];
        if (!transmit.has_value()) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总缺少必需声源角色"};
        }
        auto result = PublicSection(std::move(*transmit));
        if (!single) {
            auto& receiveSlot = second[index];
            if (!receiveSlot.has_value()) {
                return CalculationError{CalculationErrorCode::kProtocol, "汇总缺少接收声源角色"};
            }
            const auto& receive = *receiveSlot;
            if (result.rangeM != receive.field.rangeM || result.depthM != receive.field.depthM ||
                result.tlDb.size() != receive.field.tlDb.size() || result.bearingDeg != receive.identity.bearingDeg ||
                result.frequencyHz != receive.frequencyHz ||
                !SameProvenance(result.provenance, receive.preparation.provenance) ||
                result.preparationRule != receive.preparation.preparationRule ||
                result.warnings != receive.preparation.warnings) {
                return CalculationError{CalculationErrorCode::kProtocol, "配对结果的实际坐标、来源或物理输入不同"};
            }
            for (std::size_t cell = 0; cell < result.tlDb.size(); ++cell) {
                result.tlDb[cell] = (result.tlDb[cell] + receive.field.tlDb[cell]) / 2.0;
            }
            result.minTlDb = *std::min_element(result.tlDb.begin(), result.tlDb.end());
            result.displayMinTlDb = (result.displayMinTlDb + receive.field.displayMinTlDb) / 2.0;
            result.sourceDepthsM.push_back(receive.sourceDepthM);
            result.effectiveParameters.push_back(receive.field.effectiveParameters);
        }
        output.sections.push_back(std::move(result));
    }
    return output;
}
}  // namespace dcp::acoustic
