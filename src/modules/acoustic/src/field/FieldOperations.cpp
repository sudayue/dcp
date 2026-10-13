
#include <algorithm>
#include <cmath>
#include <utility>

#include "acoustic/Acoustic.h"

namespace dcp::acoustic {
namespace {
bool HasValidShape(const SectionField& field)
{
    if (!std::isfinite(field.minTl) || !std::isfinite(field.displayMinTl)) {
        return false;
    }
    const auto columns = field.range.size();
    if (columns == 0) {
        return field.depth.empty() && field.tl.empty();
    }
    if (columns > kMaxAcousticCells || field.depth.size() > kMaxAcousticCells / columns ||
        field.tl.size() != columns * field.depth.size()) {
        return false;
    }
    const auto validAxis = [](const auto& axis) {
        for (std::size_t index = 0; index < axis.size(); ++index) {
            if (!std::isfinite(axis[index]) || (index > 0 && axis[index] <= axis[index - 1])) {
                return false;
            }
        }
        return true;
    };
    return validAxis(field.range) && validAxis(field.depth) &&
           std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return std::isfinite(value); });
}
}  // namespace

std::variant<SectionField, InputFailure> MakeConstantField(NoPropagationSpec specification)
{
    constexpr std::size_t kNoPropagationLayers = 70;
    constexpr double kNoPropagationTl = 160.0;
    if (specification.rangeCount == 0 || specification.rangeCount > kMaxAcousticCells / kNoPropagationLayers ||
        !std::isfinite(specification.startRange) || specification.startRange < 0.0 ||
        !std::isfinite(specification.rangeStep) || specification.rangeStep <= 0.0 ||
        !std::isfinite(specification.depthStep) || specification.depthStep <= 0.0) {
        return InputFailure{"无传播索引网格无效或超过容量"};
    }
    if (const auto failure = InputContract::CheckParameters(specification.solver)) {
        return *failure;
    }
    const auto finalRange = specification.startRange + specification.rangeStep * (specification.rangeCount - 1);
    const auto finalDepth = specification.depthStep * (kNoPropagationLayers - 1);
    if (!std::isfinite(finalRange) || !std::isfinite(finalDepth)) {
        return InputFailure{"无传播索引轴末点溢出"};
    }
    SectionField output;
    output.range.reserve(specification.rangeCount);
    output.depth.reserve(kNoPropagationLayers);
    for (std::size_t index = 0; index < specification.rangeCount; ++index) {
        output.range.push_back(specification.startRange + specification.rangeStep * index);
    }
    for (std::size_t index = 0; index < kNoPropagationLayers; ++index) {
        output.depth.push_back(specification.depthStep * index);
    }
    output.tl.assign(specification.rangeCount * kNoPropagationLayers, kNoPropagationTl);
    output.minTl = kNoPropagationTl;
    output.displayMinTl = kNoPropagationTl;
    output.effectiveParameters = std::move(specification.solver);
    return output;
}

std::variant<SectionField, ResultFailure> AverageFields(SectionField receive, SectionField transmit)
{
    if (!HasValidShape(receive) || !HasValidShape(transmit) || receive.range.size() != transmit.range.size()) {
        return ResultFailure{"索引平均要求完整矩阵和相同列数"};
    }
    // 原外层场在未计算的尾层仍为 160；后执行 TX 决定交付轴与层数。
    for (std::size_t cell = 0; cell < transmit.tl.size(); ++cell) {
        double receiveValue = 160.0;
        if (cell < receive.tl.size()) {
            receiveValue = receive.tl[cell];
        }
        transmit.tl[cell] = (receiveValue + transmit.tl[cell]) / 2.0;
    }
    transmit.minTl = 0.0;
    if (!transmit.tl.empty()) {
        transmit.minTl = *std::min_element(transmit.tl.begin(), transmit.tl.end());
    }
    transmit.displayMinTl = (receive.displayMinTl + transmit.displayMinTl) / 2.0;
    return transmit;
}

std::variant<SectionField, ResultFailure> CropField(SectionField field, std::size_t selectedLayerCount)
{
    if (!HasValidShape(field) || selectedLayerCount > field.depth.size()) {
        return ResultFailure{"裁剪层数超过完整场的深度前缀"};
    }
    field.depth.resize(selectedLayerCount);
    field.tl.resize(selectedLayerCount * field.range.size());
    field.minTl = 0.0;
    if (!field.tl.empty()) {
        field.minTl = *std::min_element(field.tl.begin(), field.tl.end());
    }
    return field;
}

std::optional<ResultFailure> CheckSectionResult(const SectionOutput& result, const SectionResultContract& expected)
{
    const auto fail = [](const char* message) { return ResultFailure{message}; };
    if (result.frequency != expected.frequency || result.sourceDepth != expected.sourceDepth ||
        result.preparation != expected.preparation) {
        return fail("声场结果的频率、源深度或准备记录不一致");
    }
    if (result.field.tl.size() != expected.grid.rangeCount * expected.grid.depthCount ||
        !InputContract::MatchesAxis(
            result.field.range, expected.grid.startRange, expected.grid.endRange, expected.grid.rangeCount
        ) ||
        !InputContract::MatchesAxis(
            result.field.depth, expected.grid.startDepth, expected.grid.endDepth, expected.grid.depthCount
        )) {
        return fail("声场结果实际网格与请求合同不一致");
    }
    if (result.field.effectiveParameters != expected.effectiveParameters) {
        return fail("声场结果有效参数与固定求解合同不一致");
    }
    return std::nullopt;
}

std::optional<ResultFailure> CheckSectionResult(
    const Source& source, const SolverSettings& effectiveSolver, const FieldResult& field,
    const PreparationRecord& preparation, const FieldResultContract& expected
)
{
    if (source != expected.source || preparation != expected.preparation) {
        return ResultFailure{"声场结果的实际声源或准备记录不一致"};
    }
    if (effectiveSolver != expected.effectiveSolver) {
        return ResultFailure{"声场结果有效设置与固定求解合同不一致"};
    }
    if (!field.data || !field.statistics.minimum || !field.statistics.displayThreshold) {
        return ResultFailure{"成功断面结果缺少实际声场或统计值"};
    }
    const auto& data = *field.data;
    if (!InputContract::ResultBytes(expected.grid) ||
        data.loss.size() != expected.grid.rangeCount * expected.grid.depthCount ||
        !InputContract::MatchesAxis(
            data.grid.ranges, expected.grid.startRange, expected.grid.endRange, expected.grid.rangeCount
        ) ||
        !InputContract::MatchesAxis(
            data.grid.depths, expected.grid.startDepth, expected.grid.endDepth, expected.grid.depthCount
        )) {
        return ResultFailure{"声场结果实际网格与请求合同不一致"};
    }
    return std::nullopt;
}
TlSection ComposeSection(double bearingDeg, SectionOutput result)
{
    TlSection output;
    output.bearing = bearingDeg;
    output.frequency = result.frequency;
    output.sourceDepths = {result.sourceDepth};
    output.range = std::move(result.field.range);
    output.depth = std::move(result.field.depth);
    output.tl = std::move(result.field.tl);
    output.minTl = result.field.minTl;
    output.displayMinTl = result.field.displayMinTl;
    output.effectiveParameters.push_back(std::move(result.field.effectiveParameters));
    output.provenance = std::move(result.preparation.provenance);
    output.preparationRule = std::move(result.preparation.preparationRule);
    output.warnings = std::move(result.preparation.warnings);
    return output;
}

std::variant<TlSection, ResultFailure> ComposeSection(double bearingDeg, SectionOutput transmit, SectionOutput receive)
{
    if (transmit.field.tl.empty() || transmit.field.range != receive.field.range ||
        transmit.field.depth != receive.field.depth || transmit.field.tl.size() != receive.field.tl.size() ||
        transmit.frequency != receive.frequency || transmit.preparation != receive.preparation) {
        return ResultFailure{"配对结果的实际坐标、来源或物理输入不同"};
    }
    auto result = ComposeSection(bearingDeg, std::move(transmit));
    for (std::size_t cell = 0; cell < result.tl.size(); ++cell) {
        result.tl[cell] = (result.tl[cell] + receive.field.tl[cell]) / 2.0;
    }
    result.minTl = *std::min_element(result.tl.begin(), result.tl.end());
    result.displayMinTl = (result.displayMinTl + receive.field.displayMinTl) / 2.0;
    result.sourceDepths.push_back(receive.sourceDepth);
    result.effectiveParameters.push_back(std::move(receive.field.effectiveParameters));
    return result;
}
}  // namespace dcp::acoustic
