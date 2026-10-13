#include "CodecValues.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include "CodecEnums.h"

namespace dcp::acoustic::codec_detail {
namespace {
void CheckUtf8(std::string_view text)
{
    std::size_t index = 0;
    while (index < text.size()) {
        const auto first = static_cast<unsigned char>(text[index++]);
        if (first < 128) {
            continue;
        }
        unsigned remaining = 0;
        std::uint32_t code = 0;
        std::uint32_t minimum = 0;
        if (first >= 0xc2 && first <= 0xdf) {
            remaining = 1;
            code = first & 0x1fU;
            minimum = 0x80;
        } else if (first >= 0xe0 && first <= 0xef) {
            remaining = 2;
            code = first & 0x0fU;
            minimum = 0x800;
        } else if (first >= 0xf0 && first <= 0xf4) {
            remaining = 3;
            code = first & 0x07U;
            minimum = 0x10000;
        } else {
            throw std::invalid_argument("声学 v2 文本不是合法 UTF-8");
        }
        Require(remaining <= text.size() - index, "声学 v2 UTF-8 文本截断");
        for (unsigned offset = 0; offset < remaining; ++offset) {
            const auto next = static_cast<unsigned char>(text[index++]);
            Require((next & 0xc0U) == 0x80U, "声学 v2 UTF-8 续字节无效");
            code = (code << 6U) | (next & 0x3fU);
        }
        Require(code >= minimum && code <= 0x10ffff && (code < 0xd800 || code > 0xdfff), "声学 v2 UTF-8 标量无效");
    }
}
}  // namespace
void Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::invalid_argument(message);
    }
}

void RequireCapacity(bool condition, const char* message)
{
    if (!condition) {
        throw CapacityFailure(message);
    }
}

void CheckText(std::string_view value, std::size_t maximum, bool required)
{
    Require(
        (!required || !value.empty()) && value.size() <= maximum &&
            std::none_of(value.begin(), value.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }),
        "声学 v2 文本缺失、超限或包含控制字符"
    );
    CheckUtf8(value);
}

void CheckAxis(const std::vector<double>& values, bool allowEmpty)
{
    Require(allowEmpty || !values.empty(), "声学 v2 实际轴缺失");
    RequireCapacity(values.size() <= kMaxAxisPoints, "声学 v2 实际轴数量超限");
    for (std::size_t index = 0; index < values.size(); ++index) {
        Require(
            std::isfinite(values[index]) && (index == 0 || values[index - 1] < values[index]),
            "声学 v2 实际轴非有限或不严格递增"
        );
    }
}

void CheckKey(const SectionKey& key)
{
    Require(
        key.caseIndex && key.directionIndex && *key.caseIndex < kMaxCases && *key.directionIndex < kMaxAxisPoints,
        "声学 v2 断面键索引缺失或超限"
    );
    (void)EncodeEnum(key.role);
}

void CheckSource(const Source& source)
{
    CheckSource(source.frequency, source.depth, source.array ? &*source.array : nullptr);
}

void CheckSource(double frequency, double depth, const VerticalArray* actualArray)
{
    Require(std::isfinite(frequency) && frequency > 0 && std::isfinite(depth), "声学 v2 声源频率或深度无效");
    if (actualArray) {
        const auto& array = *actualArray;
        Require(!array.elementDepths.empty(), "声学 v2 array 存在但实际阵元缺失");
        RequireCapacity(array.elementDepths.size() <= 64, "声学 v2 实际阵列容量超限");
        Require(
            std::isfinite(array.steeringAngle) && (array.phaseSign == -1 || array.phaseSign == 1),
            "声学 v2 实际阵列缺失或相位配置无效"
        );
        for (const double depth : array.elementDepths) {
            Require(std::isfinite(depth), "声学 v2 实际阵元深度非有限");
        }
    }
}

void CheckSolver(const SolverSettings& value)
{
    (void)EncodeEnum(value.fieldMode);
    (void)EncodeEnum(value.beamType);
    (void)EncodeEnum(value.beamWidth);
    (void)EncodeEnum(value.beamCurvature);
    (void)EncodeEnum(value.soundSpeedInterpolation);
    Require(value.rayCount > 0, "声学 v2 求解声线数量缺失");
    RequireCapacity(value.rayCount <= 100000, "声学 v2 求解声线容量超限");
    Require(
        std::isfinite(value.minLaunchAngle) && std::isfinite(value.maxLaunchAngle) && std::isfinite(value.step) &&
            value.step >= 0 && std::isfinite(value.boxRange) && value.boxRange >= 0 && std::isfinite(value.boxDepth) &&
            value.boxDepth >= 0,
        "声学 v2 求解设置数量或标量无效"
    );
}

void CheckGridSpecification(const ReceiverGrid& value)
{
    Require(value.rangeCount > 0 && value.depthCount > 0, "声学 v2 声明网格计数缺失");
    RequireCapacity(
        value.rangeCount <= kMaxAxisPoints && value.depthCount <= kMaxSectionGridCells / value.rangeCount,
        "声学 v2 声明网格容量超限"
    );
    Require(
        std::isfinite(value.startRange) && std::isfinite(value.endRange) && std::isfinite(value.startDepth) &&
            std::isfinite(value.endDepth) && (value.rangeCount == 1 || value.startRange < value.endRange) &&
            (value.depthCount == 1 || value.startDepth < value.endDepth),
        "声学 v2 声明网格数量、端点或乘积无效"
    );
}

void CheckPreparation(const PreparationRecord& value)
{
    CheckText(value.preparationRule, 256);
    RequireCapacity(
        value.provenance.size() <= kMaxProvenance && value.warnings.size() <= kMaxWarnings, "声学 v2 来源或告警数量超限"
    );
    for (const auto& source : value.provenance) {
        CheckText(source.datasetId, 256);
        CheckText(source.quantity, 128);
        CheckText(source.fingerprint, 256);
    }
    for (const auto& warning : value.warnings) {
        CheckText(warning, 1024);
    }
}

namespace {
void CheckStatistics(const FieldStatistics& value)
{
    Require(
        (!value.minimum || std::isfinite(*value.minimum)) &&
            (!value.displayThreshold || std::isfinite(*value.displayThreshold)),
        "声学 v2 统计值非有限"
    );
}

void AddCapacity(std::size_t& total, std::size_t count, std::size_t itemSize = 1)
{
    RequireCapacity(
        itemSize != 0 && count <= (std::numeric_limits<std::size_t>::max() - total) / itemSize,
        "声学 v2 自有容量累计溢出"
    );
    total += count * itemSize;
}

std::size_t StringCapacity(const std::string& value)
{
    return value.capacity() + 1;
}

void WriteStatistics(WireWriter& output, const FieldStatistics& value)
{
    if (value.minimum) {
        output.Double(1, *value.minimum);
    }
    if (value.displayThreshold) {
        output.Double(2, *value.displayThreshold);
    }
}

FieldStatistics ReadStatistics(std::string_view bytes)
{
    FieldStatistics value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.minimum = DoubleValue(field.scalar);
        } else if (field.number == 2) {
            value.displayThreshold = DoubleValue(field.scalar);
        }
    }
    return value;
}

void WriteGrid(WireWriter& output, const Grid& value)
{
    output.Doubles(1, value.ranges);
    output.Doubles(2, value.depths);
}

Grid ReadGrid(std::string_view bytes)
{
    Grid value;
    value.ranges.reserve(DoubleCount(bytes, 1));
    value.depths.reserve(DoubleCount(bytes, 2));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            AppendDoubles(field, value.ranges);
        } else if (field.number == 2) {
            AppendDoubles(field, value.depths);
        }
    }
    return value;
}

void WriteSoundField(WireWriter& output, const SoundField& value)
{
    output.Message(1, [&](WireWriter& nested) { WriteGrid(nested, value.grid); });
    output.Doubles(2, value.loss);
}

SoundField ReadSoundField(std::string_view bytes)
{
    SoundField value;
    value.loss.reserve(DoubleCount(bytes, 2));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.grid = ReadGrid(field.bytes);
        } else if (field.number == 2) {
            AppendDoubles(field, value.loss);
        }
    }
    return value;
}

std::size_t MessageCount(std::string_view bytes, std::uint32_t number)
{
    WireReader reader(bytes);
    WireField field;
    std::size_t count = 0;
    while (reader.Next(field)) {
        if (field.number == number) {
            ++count;
        }
    }
    return count;
}

void WriteSummary(WireWriter& output, const SourceSummary& value)
{
    output.UInt(1, EncodeEnum(value.role));
    output.Message(2, [&](WireWriter& nested) { WriteSource(nested, value.source); });
    if (value.effectiveSolver) {
        output.Message(3, [&](WireWriter& nested) { WriteSolver(nested, *value.effectiveSolver); });
    }
    output.Message(4, [&](WireWriter& nested) { WriteGridSpecification(nested, value.originalGrid); });
    output.Message(5, [&](WireWriter& nested) { WriteStatistics(nested, value.originalStatistics); });
}

SourceSummary ReadSummary(std::string_view bytes)
{
    SourceSummary value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        switch (field.number) {
            case 1:
                value.role = DecodeSourceRole(field.scalar);
                break;
            case 2:
                value.source = ReadSource(field.bytes);
                break;
            case 3:
                value.effectiveSolver = ReadSolver(field.bytes);
                break;
            case 4:
                value.originalGrid = ReadGridSpecification(field.bytes);
                break;
            case 5:
                value.originalStatistics = ReadStatistics(field.bytes);
                break;
            default:
                break;
        }
    }
    return value;
}

void WriteDirection(WireWriter& output, const DirectionResult& value)
{
    if (!value.index) {
        throw std::invalid_argument("声学 v2 方向索引、声场或裁前摘要缺失");
    }
    output.UInt(1, *value.index);
    output.Double(2, value.direction);
    output.Message(3, [&](WireWriter& nested) { WriteField(nested, value.field); });
    for (const auto& source : value.sources) {
        output.Message(4, [&](WireWriter& nested) { WriteSummary(nested, source); });
    }
    output.Message(5, [&](WireWriter& nested) { WritePreparation(nested, value.preparation); });
}

DirectionResult ReadDirection(std::string_view bytes)
{
    DirectionResult value;
    value.sources.reserve(MessageCount(bytes, 4));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        switch (field.number) {
            case 1:
                value.index = field.scalar;
                break;
            case 2:
                value.direction = DoubleValue(field.scalar);
                break;
            case 3:
                value.field = ReadField(field.bytes);
                break;
            case 4:
                value.sources.push_back(ReadSummary(field.bytes));
                break;
            case 5:
                value.preparation = ReadPreparation(field.bytes);
                break;
            default:
                break;
        }
    }
    return value;
}

void WriteCaseParameters(WireWriter& output, const CaseParameters& value)
{
    if (!value.position.longitude || !value.position.latitude || !value.calType || !value.acType) {
        throw std::invalid_argument("声学 v2 工况索引或有效参数 presence 无效");
    }
    const auto longitude = *value.position.longitude;
    const auto latitude = *value.position.latitude;
    const auto calType = *value.calType;
    const auto acType = *value.acType;
    output.Message(1, [&](WireWriter& nested) {
        nested.Double(1, longitude);
        nested.Double(2, latitude);
    });
    output.Double(2, value.frequency);
    output.Double(3, value.sonarDepth);
    output.Double(4, value.targetDepth);
    output.UInt(5, static_cast<std::uint64_t>(static_cast<std::int64_t>(calType)));
    output.UInt(6, static_cast<std::uint64_t>(static_cast<std::int64_t>(acType)));
}

std::int32_t ReadInt32(std::uint64_t raw)
{
    const auto bits = static_cast<std::uint32_t>(raw);
    std::int32_t value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

CaseParameters ReadCaseParameters(std::string_view bytes)
{
    CaseParameters value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        switch (field.number) {
            case 1: {
                WireReader position(field.bytes);
                WireField coordinate;
                while (position.Next(coordinate)) {
                    if (coordinate.number == 1) {
                        value.position.longitude = DoubleValue(coordinate.scalar);
                    } else if (coordinate.number == 2) {
                        value.position.latitude = DoubleValue(coordinate.scalar);
                    }
                }
                break;
            }
            case 2:
                value.frequency = DoubleValue(field.scalar);
                break;
            case 3:
                value.sonarDepth = DoubleValue(field.scalar);
                break;
            case 4:
                value.targetDepth = DoubleValue(field.scalar);
                break;
            case 5:
                value.calType = ReadInt32(field.scalar);
                break;
            case 6:
                value.acType = ReadInt32(field.scalar);
                break;
            default:
                break;
        }
    }
    return value;
}

void WriteCase(WireWriter& output, const CaseResult& value)
{
    if (!value.index) {
        throw std::invalid_argument("声学 v2 工况索引或有效参数 presence 无效");
    }
    output.UInt(1, *value.index);
    output.Message(2, [&](WireWriter& nested) { WriteCaseParameters(nested, value.parameters); });
    output.UInt(3, EncodeEnum(value.outcome));
    for (const auto& direction : value.directions) {
        output.Message(4, [&](WireWriter& nested) { WriteDirection(nested, direction); });
    }
}

CaseResult ReadCase(std::string_view bytes)
{
    CaseResult value;
    value.directions.reserve(MessageCount(bytes, 4));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        switch (field.number) {
            case 1:
                value.index = field.scalar;
                break;
            case 2:
                value.parameters = ReadCaseParameters(field.bytes);
                break;
            case 3:
                value.outcome = DecodeCaseOutcome(field.scalar);
                break;
            case 4:
                value.directions.push_back(ReadDirection(field.bytes));
                break;
            default:
                break;
        }
    }
    return value;
}

void WriteExecution(WireWriter& output, const ExecutionRecord& value)
{
    output.Message(1, [&](WireWriter& nested) { WriteKey(nested, value.key); });
    output.Message(2, [&](WireWriter& nested) {
        nested.Text(1, value.implementation.pluginId);
        nested.Text(2, value.implementation.version);
        nested.Text(3, value.implementation.packageDigest);
    });
    output.Text(3, value.operation);
    output.Text(4, value.pluginInstanceId);
}

ExecutionRecord ReadExecution(std::string_view bytes)
{
    ExecutionRecord value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.key = ReadKey(field.bytes);
        } else if (field.number == 2) {
            WireReader implementation(field.bytes);
            WireField property;
            while (implementation.Next(property)) {
                if (property.number == 1) {
                    value.implementation.pluginId.assign(property.bytes);
                } else if (property.number == 2) {
                    value.implementation.version.assign(property.bytes);
                } else if (property.number == 3) {
                    value.implementation.packageDigest.assign(property.bytes);
                }
            }
        } else if (field.number == 3) {
            value.operation.assign(field.bytes);
        } else if (field.number == 4) {
            value.pluginInstanceId.assign(field.bytes);
        }
    }
    return value;
}
}  // namespace

void CheckField(const FieldResult& value)
{
    CheckStatistics(value.statistics);
    if (!value.data) {
        Require(!value.statistics.minimum, "声学 v2 无声场数据却包含 minimum");
        return;
    }
    const auto& data = *value.data;
    CheckAxis(data.grid.ranges);
    CheckAxis(data.grid.depths, true);
    RequireCapacity(
        data.grid.depths.size() <= kMaxSectionGridCells / data.grid.ranges.size(), "声学 v2 声场网格容量超限"
    );
    Require(data.loss.size() == data.grid.ranges.size() * data.grid.depths.size(), "声学 v2 实际网格与声场形状不一致");
    for (const double loss : data.loss) {
        Require(std::isfinite(loss), "声学 v2 声场存在非有限值");
    }
    Require(value.statistics.minimum.has_value() == !data.loss.empty(), "声学 v2 minimum presence 与矩阵不一致");
    if (!data.loss.empty()) {
        if (!value.statistics.minimum) {
            throw std::invalid_argument("声学 v2 minimum presence 与矩阵不一致");
        }
        Require(
            *value.statistics.minimum == *std::min_element(data.loss.begin(), data.loss.end()),
            "声学 v2 minimum 不对应当前矩阵"
        );
    }
}

void CheckCalculation(const CalculationResult& value)
{
    CheckText(value.calculationId, 128);
    Require(!value.cases.empty(), "声学 v2 完整结果工况缺失");
    RequireCapacity(
        value.cases.size() <= kMaxCases && value.executions.size() <= kMaxExecutions,
        "声学 v2 完整结果工况或回执容量超限"
    );
    std::size_t expectedExecutions = 0;
    for (std::size_t caseIndex = 0; caseIndex < value.cases.size(); ++caseIndex) {
        const auto& item = value.cases[caseIndex];
        const auto& parameters = item.parameters;
        Require(
            item.index && *item.index == caseIndex && parameters.position.longitude && parameters.position.latitude &&
                parameters.calType && parameters.acType && std::isfinite(*parameters.position.longitude) &&
                std::abs(*parameters.position.longitude) <= 180 && std::isfinite(*parameters.position.latitude) &&
                std::abs(*parameters.position.latitude) <= 90 && std::isfinite(parameters.frequency) &&
                parameters.frequency > 0 && std::isfinite(parameters.sonarDepth) &&
                std::isfinite(parameters.targetDepth),
            "声学 v2 工况索引或有效参数 presence 无效"
        );
        (void)EncodeEnum(item.outcome);
        RequireCapacity(item.directions.size() <= kMaxAxisPoints, "声学 v2 方向结果容量超限");
        Require(!item.directions.empty(), "声学 v2 工况有序方向结果缺失");
        for (std::size_t directionIndex = 0; directionIndex < item.directions.size(); ++directionIndex) {
            const auto& direction = item.directions[directionIndex];
            Require(
                direction.index && *direction.index == directionIndex && std::isfinite(direction.direction),
                "声学 v2 有序方向索引或方向值无效"
            );
            RequireCapacity(direction.sources.size() <= kMaxSources, "声学 v2 裁前角色摘要容量超限");
            CheckField(direction.field);
            CheckPreparation(direction.preparation);
            if (item.outcome == CaseOutcome::kNotCalculated) {
                Require(
                    !direction.field.data && !direction.field.statistics.minimum && direction.sources.empty(),
                    "声学 v2 未计算方向不能包含声场、minimum 或求解摘要"
                );
                if (!direction.field.statistics.displayThreshold) {
                    throw std::invalid_argument("声学 v2 未计算方向显示统计缺失");
                }
                const double display = directionIndex == 0 ? 160.0 : 0.0;
                Require(
                    *direction.field.statistics.displayThreshold == display, "声学 v2 未计算方向没有保留原显示统计"
                );
            } else if (!direction.field.data || !direction.field.statistics.displayThreshold ||
                       direction.sources.empty()) {
                throw std::invalid_argument("声学 v2 已计算方向缺少声场、显示统计或裁前摘要");
            }
            WireWriter metadata(kMaxCalculationResultBytes);
            WriteDirection(metadata, direction);
            WireWriter data(kMaxCalculationResultBytes);
            if (direction.field.data) {
                const auto& sound = *direction.field.data;
                data.Message(1, [&](WireWriter& nested) { WriteSoundField(nested, sound); });
            }
            Require(metadata.Size() >= data.Size(), "声学 v2 方向元数据线格式无效");
            RequireCapacity(
                metadata.Size() - data.Size() <= kMaxCalculationSectionMetadataBytes, "声学 v2 方向元数据容量超限"
            );
            for (std::size_t sourceIndex = 0; sourceIndex < direction.sources.size(); ++sourceIndex) {
                const auto& source = direction.sources[sourceIndex];
                (void)EncodeEnum(source.role);
                for (std::size_t previous = 0; previous < sourceIndex; ++previous) {
                    Require(direction.sources[previous].role != source.role, "声学 v2 裁前角色重复");
                }
                Require(source.source.frequency == parameters.frequency, "声学 v2 声源频率不属于当前工况");
                CheckSource(source.source);
                CheckGridSpecification(source.originalGrid);
                CheckStatistics(source.originalStatistics);
                Require(
                    source.originalStatistics.minimum && source.originalStatistics.displayThreshold,
                    "声学 v2 裁前角色统计缺失"
                );
                if (source.effectiveSolver) {
                    CheckSolver(*source.effectiveSolver);
                    RequireCapacity(expectedExecutions < kMaxExecutions, "声学 v2 实际求解角色容量超限");
                    ++expectedExecutions;
                }
            }
        }
    }
    Require(expectedExecutions == value.executions.size(), "声学 v2 实际求解角色缺少执行回执");
    for (std::size_t index = 0; index < value.executions.size(); ++index) {
        const auto& execution = value.executions[index];
        CheckKey(execution.key);
        if (!execution.key.caseIndex || !execution.key.directionIndex) {
            throw std::invalid_argument("声学 v2 断面键索引缺失或超限");
        }
        const auto caseIndex = *execution.key.caseIndex;
        const auto directionIndex = *execution.key.directionIndex;
        CheckText(execution.implementation.pluginId, 128);
        CheckText(execution.implementation.version, 128);
        CheckText(execution.implementation.packageDigest, 64);
        Require(
            execution.implementation.packageDigest.size() == 64 &&
                std::all_of(
                    execution.implementation.packageDigest.begin(), execution.implementation.packageDigest.end(),
                    [](unsigned char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); }
                ),
            "声学 v2 实际实现摘要不是规范 SHA-256"
        );
        CheckText(execution.operation, 128);
        CheckText(execution.pluginInstanceId, 128);
        Require(caseIndex < value.cases.size(), "声学 v2 回执引用不存在的工况");
        const auto& directions = value.cases[caseIndex].directions;
        Require(directionIndex < directions.size(), "声学 v2 回执引用不存在的方向");
        const auto& sources = directions[directionIndex].sources;
        Require(
            std::any_of(
                sources.begin(), sources.end(),
                [&](const SourceSummary& source) {
                    return source.role == execution.key.role && source.effectiveSolver.has_value();
                }
            ),
            "声学 v2 回执不对应实际求解角色"
        );
        for (std::size_t previous = 0; previous < index; ++previous) {
            Require(value.executions[previous].key != execution.key, "声学 v2 执行回执的业务键重复");
        }
    }
}

void WriteKey(WireWriter& output, const SectionKey& value)
{
    if (!value.caseIndex || !value.directionIndex) {
        throw std::invalid_argument("声学 v2 断面键索引缺失或超限");
    }
    output.UInt(1, *value.caseIndex);
    output.UInt(2, *value.directionIndex);
    output.UInt(3, EncodeEnum(value.role));
}

SectionKey ReadKey(std::string_view bytes)
{
    SectionKey value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.caseIndex = field.scalar;
        } else if (field.number == 2) {
            value.directionIndex = field.scalar;
        } else if (field.number == 3) {
            value.role = DecodeSourceRole(field.scalar);
        }
    }
    return value;
}

void WriteSource(WireWriter& output, const Source& value)
{
    WriteSource(output, value.frequency, value.depth, value.array ? &*value.array : nullptr);
}

void WriteSource(WireWriter& output, double frequency, double depth, const VerticalArray* actualArray)
{
    output.Double(1, frequency);
    output.Double(2, depth);
    if (actualArray) {
        output.Message(3, [&](WireWriter& nested) {
            const auto& array = *actualArray;
            nested.Doubles(1, array.elementDepths);
            nested.Double(2, array.steeringAngle);
            nested.UInt(3, array.normalizePower ? 1 : 0);
            nested.UInt(4, array.phaseSign < 0 ? 1 : 2);
        });
    }
}

Source ReadSource(std::string_view bytes)
{
    Source value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.frequency = DoubleValue(field.scalar);
        } else if (field.number == 2) {
            value.depth = DoubleValue(field.scalar);
        } else if (field.number == 3) {
            VerticalArray array;
            array.normalizePower = false;
            array.phaseSign = 0;
            array.elementDepths.reserve(DoubleCount(field.bytes, 1));
            WireReader arrayReader(field.bytes);
            WireField property;
            while (arrayReader.Next(property)) {
                if (property.number == 1) {
                    AppendDoubles(property, array.elementDepths);
                } else if (property.number == 2) {
                    array.steeringAngle = DoubleValue(property.scalar);
                } else if (property.number == 3) {
                    array.normalizePower = property.scalar != 0;
                } else if (property.number == 4) {
                    Require(property.scalar == 1 || property.scalar == 2, "声学 v2 阵列 phaseSign 无效");
                    array.phaseSign = property.scalar == 1 ? -1 : 1;
                }
            }
            value.array = std::move(array);
        }
    }
    return value;
}

void WriteSolver(WireWriter& output, const SolverSettings& value)
{
    output.UInt(1, EncodeEnum(value.fieldMode));
    output.Message(2, [&](WireWriter& nested) {
        nested.UInt(1, EncodeEnum(value.beamType));
        nested.UInt(2, EncodeEnum(value.beamWidth));
        nested.UInt(3, EncodeEnum(value.beamCurvature));
        nested.UInt(4, value.beamShift ? 1 : 0);
    });
    output.Message(3, [&](WireWriter& nested) {
        nested.UInt(1, value.rayCount);
        nested.Double(2, value.minLaunchAngle);
        nested.Double(3, value.maxLaunchAngle);
        nested.Double(4, value.step);
    });
    output.Message(4, [&](WireWriter& nested) {
        nested.Double(1, value.boxRange);
        nested.Double(2, value.boxDepth);
    });
    output.UInt(5, EncodeEnum(value.soundSpeedInterpolation));
}

SolverSettings ReadSolver(std::string_view bytes)
{
    SolverSettings value;
    value.rayCount = 0;
    value.minLaunchAngle = 0;
    value.maxLaunchAngle = 0;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.fieldMode = DecodeFieldMode(field.scalar);
        } else if (field.number == 2) {
            WireReader beam(field.bytes);
            WireField property;
            while (beam.Next(property)) {
                switch (property.number) {
                    case 1:
                        value.beamType = DecodeBeamType(property.scalar);
                        break;
                    case 2:
                        value.beamWidth = DecodeBeamWidth(property.scalar);
                        break;
                    case 3:
                        value.beamCurvature = DecodeBeamCurvature(property.scalar);
                        break;
                    case 4:
                        value.beamShift = property.scalar != 0;
                        break;
                    default:
                        break;
                }
            }
        } else if (field.number == 3) {
            WireReader rays(field.bytes);
            WireField property;
            while (rays.Next(property)) {
                switch (property.number) {
                    case 1:
                        value.rayCount = static_cast<std::size_t>(property.scalar);
                        break;
                    case 2:
                        value.minLaunchAngle = DoubleValue(property.scalar);
                        break;
                    case 3:
                        value.maxLaunchAngle = DoubleValue(property.scalar);
                        break;
                    case 4:
                        value.step = DoubleValue(property.scalar);
                        break;
                    default:
                        break;
                }
            }
        } else if (field.number == 4) {
            WireReader box(field.bytes);
            WireField property;
            while (box.Next(property)) {
                if (property.number == 1) {
                    value.boxRange = DoubleValue(property.scalar);
                } else if (property.number == 2) {
                    value.boxDepth = DoubleValue(property.scalar);
                }
            }
        } else if (field.number == 5) {
            value.soundSpeedInterpolation = DecodeSoundSpeedInterpolation(field.scalar);
        }
    }
    return value;
}

void WriteGridSpecification(WireWriter& output, const ReceiverGrid& value)
{
    output.Message(1, [&](WireWriter& nested) {
        nested.Double(1, value.startRange);
        nested.Double(2, value.endRange);
        nested.UInt(3, value.rangeCount);
    });
    output.Message(2, [&](WireWriter& nested) {
        nested.Double(1, value.startDepth);
        nested.Double(2, value.endDepth);
        nested.UInt(3, value.depthCount);
    });
}

ReceiverGrid ReadGridSpecification(std::string_view bytes)
{
    ReceiverGrid value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number != 1 && field.number != 2) {
            continue;
        }
        const bool rangeAxis = field.number == 1;
        WireReader axis(field.bytes);
        WireField property;
        while (axis.Next(property)) {
            if (property.number == 1) {
                if (rangeAxis) {
                    value.startRange = DoubleValue(property.scalar);
                } else {
                    value.startDepth = DoubleValue(property.scalar);
                }
            } else if (property.number == 2) {
                if (rangeAxis) {
                    value.endRange = DoubleValue(property.scalar);
                } else {
                    value.endDepth = DoubleValue(property.scalar);
                }
            } else if (property.number == 3) {
                if (rangeAxis) {
                    value.rangeCount = static_cast<std::size_t>(property.scalar);
                } else {
                    value.depthCount = static_cast<std::size_t>(property.scalar);
                }
            }
        }
    }
    return value;
}

void WritePreparation(WireWriter& output, const PreparationRecord& value)
{
    for (const auto& source : value.provenance) {
        output.Message(1, [&](WireWriter& nested) {
            nested.Text(1, source.datasetId);
            nested.Text(2, source.quantity);
            nested.Text(3, source.fingerprint);
            nested.UInt(4, source.timeIndex);
            nested.UInt(5, source.observationsApplied ? 1 : 0);
        });
    }
    output.Text(2, value.preparationRule);
    for (const auto& warning : value.warnings) {
        output.Text(3, warning);
    }
}

PreparationRecord ReadPreparation(std::string_view bytes)
{
    PreparationRecord value;
    value.preparationRule.clear();
    value.provenance.reserve(MessageCount(bytes, 1));
    value.warnings.reserve(MessageCount(bytes, 3));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            DataSourceRecord source;
            WireReader record(field.bytes);
            WireField property;
            while (record.Next(property)) {
                switch (property.number) {
                    case 1:
                        source.datasetId.assign(property.bytes);
                        break;
                    case 2:
                        source.quantity.assign(property.bytes);
                        break;
                    case 3:
                        source.fingerprint.assign(property.bytes);
                        break;
                    case 4:
                        source.timeIndex = static_cast<std::size_t>(property.scalar);
                        break;
                    case 5:
                        source.observationsApplied = property.scalar != 0;
                        break;
                    default:
                        break;
                }
            }
            value.provenance.push_back(std::move(source));
        } else if (field.number == 2) {
            value.preparationRule.assign(field.bytes);
        } else if (field.number == 3) {
            value.warnings.emplace_back(field.bytes);
        }
    }
    return value;
}

void WriteField(WireWriter& output, const FieldResult& value)
{
    if (value.data) {
        output.Message(1, [&](WireWriter& nested) { WriteSoundField(nested, *value.data); });
    }
    output.Message(2, [&](WireWriter& nested) { WriteStatistics(nested, value.statistics); });
}

FieldResult ReadField(std::string_view bytes)
{
    FieldResult value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.data = ReadSoundField(field.bytes);
        } else if (field.number == 2) {
            value.statistics = ReadStatistics(field.bytes);
        }
    }
    return value;
}

void WriteCalculation(WireWriter& output, const CalculationResult& value)
{
    output.Text(1, value.calculationId);
    for (const auto& item : value.cases) {
        output.Message(2, [&](WireWriter& nested) { WriteCase(nested, item); });
    }
    for (const auto& execution : value.executions) {
        output.Message(3, [&](WireWriter& nested) { WriteExecution(nested, execution); });
    }
}

CalculationResult ReadCalculation(std::string_view bytes)
{
    CalculationResult value;
    value.cases.reserve(MessageCount(bytes, 2));
    value.executions.reserve(MessageCount(bytes, 3));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.calculationId.assign(field.bytes);
        } else if (field.number == 2) {
            value.cases.push_back(ReadCase(field.bytes));
        } else if (field.number == 3) {
            value.executions.push_back(ReadExecution(field.bytes));
        }
    }
    return value;
}

std::size_t SourceCapacity(const Source& value)
{
    return value.array ? value.array->elementDepths.capacity() * sizeof(double) : 0;
}

std::size_t PreparationCapacity(const PreparationRecord& value)
{
    std::size_t total = StringCapacity(value.preparationRule);
    AddCapacity(total, value.provenance.capacity(), sizeof(DataSourceRecord));
    AddCapacity(total, value.warnings.capacity(), sizeof(std::string));
    for (const auto& source : value.provenance) {
        AddCapacity(total, StringCapacity(source.datasetId));
        AddCapacity(total, StringCapacity(source.quantity));
        AddCapacity(total, StringCapacity(source.fingerprint));
    }
    for (const auto& warning : value.warnings) {
        AddCapacity(total, StringCapacity(warning));
    }
    return total;
}

std::size_t FieldCapacity(const FieldResult& value)
{
    if (!value.data) {
        return 0;
    }
    std::size_t total = 0;
    AddCapacity(total, value.data->grid.ranges.capacity(), sizeof(double));
    AddCapacity(total, value.data->grid.depths.capacity(), sizeof(double));
    AddCapacity(total, value.data->loss.capacity(), sizeof(double));
    return total;
}

std::size_t CalculationCapacity(const CalculationResult& value)
{
    std::size_t total = sizeof(value);
    AddCapacity(total, StringCapacity(value.calculationId));
    AddCapacity(total, value.cases.capacity(), sizeof(CaseResult));
    AddCapacity(total, value.executions.capacity(), sizeof(ExecutionRecord));
    for (const auto& item : value.cases) {
        AddCapacity(total, item.directions.capacity(), sizeof(DirectionResult));
        for (const auto& direction : item.directions) {
            AddCapacity(total, FieldCapacity(direction.field));
            AddCapacity(total, PreparationCapacity(direction.preparation));
            AddCapacity(total, direction.sources.capacity(), sizeof(SourceSummary));
            for (const auto& source : direction.sources) {
                AddCapacity(total, SourceCapacity(source.source));
            }
        }
    }
    for (const auto& execution : value.executions) {
        AddCapacity(total, StringCapacity(execution.implementation.pluginId));
        AddCapacity(total, StringCapacity(execution.implementation.version));
        AddCapacity(total, StringCapacity(execution.implementation.packageDigest));
        AddCapacity(total, StringCapacity(execution.operation));
        AddCapacity(total, StringCapacity(execution.pluginInstanceId));
    }
    return total;
}

void CheckPeak(std::size_t payload, std::size_t owned, std::size_t maximum)
{
    RequireCapacity(payload <= maximum && owned <= maximum - payload, "声学 v2 接收正文与自有结果峰值超限");
}

DecodeOptions ResolveOptions(const DecodeOptions& requested, std::size_t frameLimit, std::size_t defaultMemory)
{
    auto resolved = requested;
    if (resolved.frameLimit == 0) {
        resolved.frameLimit = frameLimit;
    }
    if (resolved.memoryLimit == 0) {
        resolved.memoryLimit = defaultMemory;
    }
    RequireCapacity(
        resolved.frameLimit <= frameLimit && resolved.memoryLimit > 0, "声学 v2 解码帧上限或工作内存额度无效"
    );
    return resolved;
}
}  // namespace dcp::acoustic::codec_detail
