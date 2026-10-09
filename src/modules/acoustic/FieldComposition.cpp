
#include "FieldComposition.h"

#include <algorithm>
#include <utility>

#include "InputContract.h"

namespace dcp::acoustic {
std::optional<ResultFailure> CheckSectionResult(const SectionOutput& result, const SectionResultContract& expected)
{
    const auto fail = [](const char* message) { return ResultFailure{message}; };
    if (result.frequencyHz != expected.frequencyHz || result.sourceDepthM != expected.sourceDepthM ||
        result.preparation != expected.preparation) {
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
    if (result.field.effectiveParameters != expected.effectiveParameters) {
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
    if (transmit.field.tlDb.empty() || transmit.field.rangeM != receive.field.rangeM ||
        transmit.field.depthM != receive.field.depthM || transmit.field.tlDb.size() != receive.field.tlDb.size() ||
        transmit.frequencyHz != receive.frequencyHz || transmit.preparation != receive.preparation) {
        return ResultFailure{"配对结果的实际坐标、来源或物理输入不同"};
    }
    auto result = ComposeSection(bearingDeg, std::move(transmit));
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
