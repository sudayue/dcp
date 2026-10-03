#include "ResultAssembler.h"

#include <algorithm>
#include <cmath>
#include <utility>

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
std::vector<double> ExpectedAxis(double start, double end, std::size_t count)
{
    std::vector<double> result(count, start);
    if (count > 1) {
        const double step = (end - start) / static_cast<double>(count - 1);
        for (std::size_t index = 0; index + 1 < count; ++index) {
            result[index] = start + static_cast<double>(index) * step;
        }
        result.back() = end;
    }
    return result;
}
TlSection PublicSection(SectionResult result)
{
    TlSection output;
    output.bearingDeg = result.bearingDeg;
    output.frequencyHz = result.frequencyHz;
    output.sourceDepthsM = {result.sourceDepthM};
    output.rangeM = std::move(result.rangeM);
    output.depthM = std::move(result.depthM);
    output.tlDb = std::move(result.tlDb);
    output.minTlDb = result.minTlDb;
    output.displayMinTlDb = result.displayMinTlDb;
    output.effectiveParameters = {std::move(result.effectiveParameters)};
    output.provenance = std::move(result.provenance);
    output.preparationRule = std::move(result.preparationRule);
    output.warnings = std::move(result.warnings);
    return output;
}
}  // namespace

ExpectedSection ExpectSection(const SectionTask& task)
{
    return {task.calculationId,
            task.taskId,
            task.sectionIndex,
            task.sourceRole,
            task.bearingDeg,
            task.frequencyHz,
            task.sourceDepthM,
            task.grid,
            task.solver,
            task.environment.provenance,
            task.environment.preparationRule,
            task.environment.warnings};
}

std::optional<CalculationError> ValidateSectionResult(const SectionResult& result, const ExpectedSection& expected)
{
    const auto fail = [](const char* message) { return CalculationError{CalculationErrorCode::kProtocol, message}; };
    if (result.calculationId != expected.calculationId || result.taskId != expected.taskId ||
        result.sectionIndex != expected.sectionIndex || result.sourceRole != expected.sourceRole ||
        result.bearingDeg != expected.bearingDeg || result.frequencyHz != expected.frequencyHz ||
        result.sourceDepthM != expected.sourceDepthM || !SameProvenance(result.provenance, expected.provenance) ||
        result.preparationRule != expected.preparationRule || result.warnings != expected.warnings) {
        return fail("声场结果的任务、角色、物理输入或来源关联不一致");
    }
    if (result.rangeM != ExpectedAxis(expected.grid.startRangeM, expected.grid.endRangeM, expected.grid.rangeCount) ||
        result.depthM != ExpectedAxis(expected.grid.startDepthM, expected.grid.endDepthM, expected.grid.depthCount)) {
        return fail("声场结果实际网格与请求合同不一致");
    }
    const auto& actual = result.effectiveParameters;
    const auto& requested = expected.solver;
    double step = static_cast<float>(requested.stepM);
    if (std::abs(step) < 1e-6) {
        step = expected.grid.endDepthM / 10.0f;
    }
    if (actual.fieldMode != requested.fieldMode || actual.beamType != requested.beamType ||
        actual.beamWidth != requested.beamWidth || actual.beamCurvature != requested.beamCurvature ||
        actual.beamShift != requested.beamShift || actual.absorptionModel != requested.absorptionModel ||
        actual.bottomBoundary != requested.bottomBoundary || actual.surfaceBoundary != requested.surfaceBoundary ||
        actual.soundSpeedInterpolation != requested.soundSpeedInterpolation || actual.rayCount != requested.rayCount ||
        actual.stepM != step || actual.minLaunchAngleDeg != static_cast<float>(requested.minLaunchAngleDeg) ||
        actual.maxLaunchAngleDeg != static_cast<float>(requested.maxLaunchAngleDeg) ||
        actual.boxRangeM != static_cast<float>(requested.boxRangeM / 1000.0) * 1000.0 ||
        actual.boxDepthM != static_cast<float>(requested.boxDepthM) ||
        !SameArray(actual.verticalArray, requested.verticalArray)) {
        return fail("声场结果有效参数与固定求解合同不一致");
    }
    return std::nullopt;
}

std::variant<TlResult, CalculationError> AssembleResults(std::string calculationId, CalculationMode mode,
                                                         ImplementationInfo implementation,
                                                         std::vector<SectionResult> results, std::size_t sectionCount)
{
    const bool single = mode == CalculationMode::kSingle;
    if (sectionCount == 0 || sectionCount > 64 || results.size() != sectionCount * (single ? 1 : 2)) {
        return CalculationError{CalculationErrorCode::kProtocol, "声场结果数量不完整"};
    }
    std::vector<std::optional<SectionResult>> first(sectionCount);
    std::vector<std::optional<SectionResult>> second(sectionCount);
    for (auto& result : results) {
        if (result.rangeM.empty() || result.depthM.empty() || result.tlDb.empty() ||
            result.tlDb.size() != result.rangeM.size() * result.depthM.size()) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总结果的网格或数据维度无效"};
        }
        if (result.calculationId != calculationId || result.sectionIndex >= sectionCount ||
            (single && result.sourceRole != SourceRole::kSingle) ||
            (!single && result.sourceRole != SourceRole::kTransmit && result.sourceRole != SourceRole::kReceive)) {
            return CalculationError{CalculationErrorCode::kProtocol, "汇总结果的关联或声源角色无效"};
        }
        auto& slot =
            result.sourceRole == SourceRole::kReceive ? second[result.sectionIndex] : first[result.sectionIndex];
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
            if (result.rangeM != receive.rangeM || result.depthM != receive.depthM ||
                result.tlDb.size() != receive.tlDb.size() || result.bearingDeg != receive.bearingDeg ||
                result.frequencyHz != receive.frequencyHz || !SameProvenance(result.provenance, receive.provenance) ||
                result.preparationRule != receive.preparationRule || result.warnings != receive.warnings) {
                return CalculationError{CalculationErrorCode::kProtocol, "配对结果的实际坐标、来源或物理输入不同"};
            }
            for (std::size_t cell = 0; cell < result.tlDb.size(); ++cell) {
                result.tlDb[cell] = (result.tlDb[cell] + receive.tlDb[cell]) / 2.0;
            }
            result.minTlDb = *std::min_element(result.tlDb.begin(), result.tlDb.end());
            result.displayMinTlDb = (result.displayMinTlDb + receive.displayMinTlDb) / 2.0;
            result.sourceDepthsM.push_back(receive.sourceDepthM);
            result.effectiveParameters.push_back(receive.effectiveParameters);
        }
        output.sections.push_back(std::move(result));
    }
    return output;
}
}  // namespace dcp::acoustic
