#include "ResultAssembler.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "AcousticCase.h"
#include "request/AcousticInput.h"

namespace dcp::acoustic_plugin {
namespace {
std::size_t Add(std::size_t left, std::size_t right) noexcept
{
    if (right > std::numeric_limits<std::size_t>::max() - left) {
        return std::numeric_limits<std::size_t>::max();
    }
    return left + right;
}
std::size_t Bytes(std::size_t count, std::size_t width) noexcept
{
    if (count > std::numeric_limits<std::size_t>::max() / width) {
        return std::numeric_limits<std::size_t>::max();
    }
    return count * width;
}
acoustic::ReceiverGrid OriginalGrid(const acoustic::SectionField& field)
{
    acoustic::ReceiverGrid grid;
    grid.rangeCount = field.range.size();
    grid.depthCount = field.depth.size();
    if (!field.range.empty()) {
        grid.startRange = field.range.front();
        grid.endRange = field.range.back();
    }
    if (!field.depth.empty()) {
        grid.startDepth = field.depth.front();
        grid.endDepth = field.depth.back();
    }
    return grid;
}
acoustic::SectionField TakeSectionField(
    acoustic::SoundField data, double minimum, double displayThreshold, const acoustic::SolverSettings& solver
)
{
    acoustic::SectionField output;
    output.range = std::move(data.grid.ranges);
    output.depth = std::move(data.grid.depths);
    output.tl = std::move(data.loss);
    output.minTl = minimum;
    output.displayMinTl = displayThreshold;
    output.effectiveParameters.settings = solver;
    return output;
}
}  // namespace

acoustic::Source MakeSource(const acoustic::SectionInput& input)
{
    acoustic::Source source{input.frequency, input.sourceDepth, std::nullopt};
    if (input.solver.verticalArray.enabled) {
        source.array = input.solver.verticalArray.actual;
    }
    return source;
}
acoustic::FieldResult TakeFieldResult(acoustic::SectionField field)
{
    acoustic::FieldResult result;
    if (!field.range.empty() || !field.depth.empty() || !field.tl.empty()) {
        result.data.emplace(acoustic::SoundField{{std::move(field.range), std::move(field.depth)}, std::move(field.tl)}
        );
        if (!result.data->loss.empty()) {
            result.statistics.minimum = field.minTl;
        }
    }
    result.statistics.displayThreshold = field.displayMinTl;
    return result;
}
CollectedSource CollectLocalSource(
    acoustic::SourceRole role, acoustic::Source source, acoustic::SectionField field,
    acoustic::PreparationRecord preparation
)
{
    acoustic::SourceSummary summary{
        role,
        std::move(source),
        std::nullopt,
        OriginalGrid(field),
        {field.tl.empty() ? std::nullopt : std::optional<double>(field.minTl), field.displayMinTl}
    };
    return {std::move(summary), std::move(field), std::move(preparation)};
}
std::variant<CollectedSource, acoustic::ResultFailure> AcceptSectionResult(
    acoustic::SectionResult result, const ExpectedSection& expected
)
{
    if (result.key != expected.key) {
        return acoustic::ResultFailure{"声场结果的工况、方位或角色关联不一致"};
    }
    if (const auto failure = acoustic::CheckSectionResult(
            result.source, result.effectiveSolver, result.field, result.preparation, expected.physical
        )) {
        return *failure;
    }
    // 纯物理合同已核完整字段；这里展开同一optional的稳定借用，转换只接收确定的拥有值。
    auto& maybeData = result.field.data;
    const auto& minimum = result.field.statistics.minimum;
    const auto& displayThreshold = result.field.statistics.displayThreshold;
    if (!maybeData || !minimum || !displayThreshold) {
        return acoustic::ResultFailure{"通过物理检查的远端声场缺少完整字段"};
    }
    auto field = TakeSectionField(std::move(*maybeData), *minimum, *displayThreshold, result.effectiveSolver);
    acoustic::SourceSummary summary{};
    summary.role = result.key.role;
    summary.source.frequency = result.source.frequency;
    summary.source.depth = result.source.depth;
    if (result.source.array) {
        summary.source.array.emplace();
        auto& array = *summary.source.array;
        array.elementDepths = std::move(result.source.array->elementDepths);
        array.steeringAngle = result.source.array->steeringAngle;
        array.normalizePower = result.source.array->normalizePower;
        array.phaseSign = result.source.array->phaseSign;
    }
    summary.effectiveSolver = result.effectiveSolver;
    summary.originalGrid = OriginalGrid(field);
    summary.originalStatistics = {field.minTl, field.displayMinTl};
    return CollectedSource{std::move(summary), std::move(field), std::move(result.preparation)};
}
std::variant<acoustic::CaseResult, acoustic::ResultFailure> AssembleResults(
    const AcousticCase& item, const AcousticPropagation& propagation, std::vector<CollectedSource> results
)
{
    if (propagation.directions.empty()) {
        return acoustic::ResultFailure{"工况没有完整有序方向"};
    }
    acoustic::CaseResult output;
    output.index = item.Index();
    output.parameters = {
        {item.Longitude(), item.Latitude()},
        item.Frequency(),
        item.SonarDepth(),
        item.TargetDepth(),
        item.CalType(),
        propagation.acType
    };
    output.directions.reserve(propagation.directions.size());
    if (!item.IsCalculated(propagation.acType)) {
        if (!results.empty()) {
            return acoustic::ResultFailure{"未计算工况不得混入声场角色结果"};
        }
        output.outcome = acoustic::CaseOutcome::kNotCalculated;
        for (std::size_t direction = 0; direction < propagation.directions.size(); ++direction) {
            output.directions.emplace_back();
            auto& value = output.directions.back();
            value.index = direction;
            value.direction = propagation.directions[direction];
            value.field.statistics.displayThreshold = direction == 0 ? 160.0 : 0.0;
        }
        return output;
    }
    const auto sources = item.Sources();
    if (propagation.directions.size() > std::numeric_limits<std::size_t>::max() / sources.size() ||
        results.size() != propagation.directions.size() * sources.size()) {
        return acoustic::ResultFailure{"工况声场角色数量不完整"};
    }
    output.outcome = acoustic::CaseOutcome::kCalculated;
    std::vector<acoustic::SectionField> combined;
    combined.reserve(propagation.directions.size());
    for (std::size_t direction = 0; direction < propagation.directions.size(); ++direction) {
        auto& first = results[direction * sources.size()];
        if (first.summary.role != sources.front().sourceRole) {
            return acoustic::ResultFailure{"工况首角色顺序不符合原RX/TX合同"};
        }
        acoustic::DirectionResult value;
        value.index = direction;
        value.direction = propagation.directions[direction];
        value.preparation = first.preparation;
        value.sources.push_back(std::move(first.summary));
        if (sources.size() == 1) {
            combined.push_back(std::move(first.field));
        } else {
            auto& second = results[direction * sources.size() + 1];
            if (second.summary.role != sources[1].sourceRole || first.preparation != second.preparation) {
                return acoustic::ResultFailure{"双角色顺序或准备来源记录不一致"};
            }
            value.sources.push_back(std::move(second.summary));
            auto averaged = acoustic::AverageFields(std::move(first.field), std::move(second.field));
            if (const auto* failure = std::get_if<acoustic::ResultFailure>(&averaged)) {
                return *failure;
            }
            combined.push_back(std::get<acoustic::SectionField>(std::move(averaged)));
        }
        output.directions.push_back(std::move(value));
    }
    auto prefix = combined.front().depth.size();
    for (const auto& field : combined) {
        if (!field.depth.empty() && field.depth.size() <= prefix) {
            prefix = field.depth.size();
        }
    }
    for (std::size_t direction = 0; direction < combined.size(); ++direction) {
        auto cropped = acoustic::CropField(std::move(combined[direction]), prefix);
        if (const auto* failure = std::get_if<acoustic::ResultFailure>(&cropped)) {
            return *failure;
        }
        output.directions[direction].field = TakeFieldResult(std::get<acoustic::SectionField>(std::move(cropped)));
    }
    return output;
}
std::size_t PreparationMemorySize(const acoustic::PreparationRecord& preparation) noexcept
{
    auto bytes =
        Add(Bytes(preparation.provenance.capacity(), sizeof(acoustic::DataSourceRecord)),
            Bytes(preparation.warnings.capacity(), sizeof(std::string)));
    bytes = Add(bytes, Add(preparation.preparationRule.capacity(), 1));
    for (const auto& source : preparation.provenance) {
        bytes =
            Add(bytes, Add(Add(Add(source.datasetId.capacity(), 1), Add(source.quantity.capacity(), 1)),
                           Add(source.fingerprint.capacity(), 1)));
    }
    for (const auto& warning : preparation.warnings) {
        bytes = Add(bytes, Add(warning.capacity(), 1));
    }
    return bytes;
}
std::size_t SourceMemorySize(const acoustic::Source& source) noexcept
{
    if (!source.array) {
        return 0;
    }
    return Bytes(source.array->elementDepths.capacity(), sizeof(double));
}
std::size_t FieldMemorySize(const acoustic::SectionField& field) noexcept
{
    return Bytes(
        Add(Add(Add(field.range.capacity(), field.depth.capacity()), field.tl.capacity()),
            field.effectiveParameters.verticalArray.actual.elementDepths.capacity()),
        sizeof(double)
    );
}
std::size_t FieldMemorySize(const acoustic::FieldResult& field) noexcept
{
    if (!field.data) {
        return 0;
    }
    return Bytes(
        Add(Add(field.data->grid.ranges.capacity(), field.data->grid.depths.capacity()), field.data->loss.capacity()),
        sizeof(double)
    );
}
std::size_t CollectedMemorySize(const CollectedSource& source) noexcept
{
    return Add(
        Add(FieldMemorySize(source.field), SourceMemorySize(source.summary.source)),
        PreparationMemorySize(source.preparation)
    );
}
std::size_t ResultMemorySize(const acoustic::CalculationResult& result) noexcept
{
    auto bytes =
        Add(Add(result.calculationId.capacity(), 1), Bytes(result.cases.capacity(), sizeof(acoustic::CaseResult)));
    bytes = Add(bytes, Bytes(result.executions.capacity(), sizeof(acoustic::ExecutionRecord)));
    for (const auto& item : result.cases) {
        bytes = Add(bytes, Bytes(item.directions.capacity(), sizeof(acoustic::DirectionResult)));
        for (const auto& direction : item.directions) {
            bytes = Add(bytes, Add(FieldMemorySize(direction.field), PreparationMemorySize(direction.preparation)));
            bytes = Add(bytes, Bytes(direction.sources.capacity(), sizeof(acoustic::SourceSummary)));
            for (const auto& source : direction.sources) {
                bytes = Add(bytes, SourceMemorySize(source.source));
            }
        }
    }
    for (const auto& execution : result.executions) {
        bytes =
            Add(bytes, Add(Add(Add(execution.implementation.pluginId.capacity(), 1),
                               Add(execution.implementation.version.capacity(), 1)),
                           Add(execution.implementation.packageDigest.capacity(), 1)));
        bytes = Add(bytes, Add(Add(execution.operation.capacity(), 1), Add(execution.pluginInstanceId.capacity(), 1)));
    }
    return bytes;
}
}  // namespace dcp::acoustic_plugin
