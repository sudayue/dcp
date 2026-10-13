#include <array>
#include <cmath>
#include <limits>
#include <string_view>

#include <google/protobuf/descriptor.h>

#include "CodecValues.h"
#include "acoustic_v2.pb.h"

namespace dcp::acoustic::codec_detail {
namespace {
using Descriptor = google::protobuf::Descriptor;
using FieldDescriptor = google::protobuf::FieldDescriptor;

class DecodeBudget final
{
public:
    DecodeBudget(std::size_t payload, std::size_t root, std::size_t maximum)
        : m_maximum(maximum)
    {
        Reserve(payload, 1);
        Reserve(root, 1);
    }

    void Reserve(std::size_t count, std::size_t item)
    {
        RequireCapacity(item != 0 && count <= (m_maximum - m_total) / item, "声学 v2 分配前累计解码峰值超限");
        m_total += count * item;
    }

    void Unknown(std::size_t bytes)
    {
        RequireCapacity(m_unknownFields < 1024 && bytes <= 65536 - m_unknownSize, "声学 v2 未知追加字段额度超限");
        ++m_unknownFields;
        m_unknownSize += bytes;
    }

private:
    std::size_t m_maximum;
    std::size_t m_total = 0;
    std::size_t m_unknownSize = 0;
    std::size_t m_unknownFields = 0;
};

/** @brief 递归扫描只传回形状和统计事实，不拥有正文或可增长容器。 */
struct ScanInfo
{
    std::size_t ranges = 0;
    std::size_t depths = 0;
    std::size_t elements = 0;
    std::size_t count = 0;
    std::size_t dataBytes = 0;
    std::size_t dataDirections = 0;
    std::size_t noDataDirections = 0;
    double lastDepth = 0;
    double halfSpaceDepth = 0;
    double speed = 0;
    double axisStart = 0;
    double axisEnd = 0;
    double minimum = 0;
    double display = 0;
    double dataMinimum = std::numeric_limits<double>::infinity();
    bool hasMinimum = false;
    bool hasDisplay = false;
    bool hasData = false;
    bool halfSpace = false;
    bool calculated = false;
    bool hasNonpositiveSpeed = false;
};

std::uint64_t RequiredMask(std::string_view name)
{
    const auto bit = [](unsigned field) { return std::uint64_t{1} << field; };
    if (name == "AcousticPayload") {
        return bit(1);
    }
    if (name == "SectionKey") {
        return bit(1) | bit(2) | bit(3);
    }
    if (name == "Position") {
        return bit(1) | bit(2);
    }
    if (name == "AxisSpecification") {
        return bit(3);
    }
    if (name == "GridSpecification") {
        return bit(1) | bit(2);
    }
    if (name == "Material") {
        return bit(1) | bit(2) | bit(3);
    }
    if (name == "SoundSpeedField" || name == "SoundField") {
        return bit(1);
    }
    if (name == "AttenuationSettings" || name == "BoundarySettings") {
        return bit(1) | bit(2);
    }
    if (name == "Medium" || name == "SolverSettings" || name == "SectionResult") {
        return bit(1) | bit(2) | bit(3) | bit(4) | bit(5);
    }
    if (name == "VerticalArray") {
        return bit(4);
    }
    if (name == "Source" || name == "RaySettings") {
        return bit(1);
    }
    if (name == "BeamSettings" || name == "SectionTask" || name == "CaseResult" || name == "Implementation") {
        return bit(1) | bit(2) | bit(3);
    }
    if (name == "SourceRecord") {
        return bit(1) | bit(2) | bit(3);
    }
    if (name == "PreparationRecord" || name == "FieldResult") {
        return bit(2);
    }
    if (name == "SectionInput" || name == "ExecutionRecord") {
        return bit(1) | bit(2) | bit(3) | bit(4);
    }
    if (name == "SourceSummary") {
        return bit(1) | bit(2) | bit(4) | bit(5);
    }
    if (name == "DirectionResult") {
        return bit(1) | bit(3) | bit(5);
    }
    if (name == "CaseParameters") {
        return bit(1) | bit(2) | bit(5) | bit(6);
    }
    if (name == "CalculationResult") {
        return bit(1);
    }
    return 0;
}

std::size_t RepeatedLimit(const FieldDescriptor& field)
{
    const auto& name = field.name();
    if (name == "loss" || name == "speed") {
        return kMaxSectionGridCells;
    }
    if (name == "element_depths") {
        return 64;
    }
    if (name == "warnings") {
        return kMaxWarnings;
    }
    if (name == "cases") {
        return kMaxCases;
    }
    if (name == "executions") {
        return kMaxExecutions;
    }
    if (field.message_type() && field.message_type()->name() == "SourceSummary") {
        return kMaxSources;
    }
    if (field.message_type() && field.message_type()->name() == "SourceRecord") {
        return kMaxProvenance;
    }
    return kMaxAxisPoints;
}

std::size_t RepeatedStorage(const FieldDescriptor& field)
{
    if (field.type() == FieldDescriptor::TYPE_DOUBLE) {
        return sizeof(double);
    }
    if (field.type() == FieldDescriptor::TYPE_STRING) {
        return sizeof(std::string);
    }
    const auto& name = field.message_type()->name();
    if (name == "Material") {
        return sizeof(BottomMaterial);
    }
    if (name == "SourceRecord") {
        return sizeof(DataSourceRecord);
    }
    if (name == "SourceSummary") {
        return sizeof(SourceSummary);
    }
    if (name == "CaseResult") {
        return sizeof(CaseResult);
    }
    if (name == "DirectionResult") {
        return sizeof(DirectionResult);
    }
    if (name == "ExecutionRecord") {
        return sizeof(ExecutionRecord);
    }
    throw std::invalid_argument("声学 v2 重复消息不在容量合同中");
}

unsigned ExpectedWireType(const FieldDescriptor& field)
{
    if (field.type() == FieldDescriptor::TYPE_DOUBLE) {
        return 1;
    }
    if (field.type() == FieldDescriptor::TYPE_MESSAGE || field.type() == FieldDescriptor::TYPE_STRING) {
        return 2;
    }
    return 0;
}

void CheckScalar(const FieldDescriptor& descriptor, const WireField& field)
{
    switch (descriptor.type()) {
        case FieldDescriptor::TYPE_DOUBLE: {
            const auto value = DoubleValue(field.scalar);
            Require(std::isfinite(value), "声学 v2 标量非有限");
            const auto& owner = descriptor.containing_type()->name();
            if ((owner == "Source" && field.number == 1) || (owner == "CaseParameters" && field.number == 2) ||
                (owner == "Material" && field.number == 3)) {
                Require(value > 0, "声学 v2 频率或显式密度非正");
            } else if (owner == "PropagationBox" || (owner == "RaySettings" && field.number == 4) ||
                       owner == "WaveProperties") {
                Require(value >= 0, "声学 v2 物理标量为负");
            }
            break;
        }
        case FieldDescriptor::TYPE_BOOL:
            Require(field.scalar <= 1, "声学 v2 布尔值不是 0 或 1");
            break;
        case FieldDescriptor::TYPE_ENUM:
            Require(
                field.scalar > 0 && field.scalar <= static_cast<std::uint64_t>(std::numeric_limits<int>::max()) &&
                    descriptor.enum_type()->FindValueByNumber(static_cast<int>(field.scalar)),
                "声学 v2 枚举未指定或未知"
            );
            break;
        case FieldDescriptor::TYPE_UINT32:
            Require(field.scalar <= std::numeric_limits<std::uint32_t>::max(), "声学 v2 uint32 溢出");
            break;
        case FieldDescriptor::TYPE_UINT64: {
            Require(field.scalar <= std::numeric_limits<std::size_t>::max(), "声学 v2 数量超出本机 size_t");
            const auto& name = descriptor.name();
            if (name == "count") {
                const auto maximum = descriptor.containing_type()->name() == "RaySettings" ? 100000U : kMaxAxisPoints;
                Require(field.scalar > 0, "声学 v2 计数缺失");
                RequireCapacity(field.scalar <= maximum, "声学 v2 计数容量超限");
            } else if (name == "case_index") {
                Require(field.scalar < kMaxCases, "声学 v2 工况索引超限");
            } else if (name == "direction_index" || name == "index") {
                Require(field.scalar < kMaxAxisPoints, "声学 v2 方向或工况索引超限");
            }
            break;
        }
        case FieldDescriptor::TYPE_INT32:
            Require(
                field.scalar <= static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) ||
                    field.scalar >=
                        static_cast<std::uint64_t>(static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min())),
                "声学 v2 int32 标量超限"
            );
            break;
        case FieldDescriptor::TYPE_SINT32:
            Require(field.scalar == 1 || field.scalar == 2, "声学 v2 phaseSign 不属于正负一");
            break;
        default:
            throw std::invalid_argument("声学 v2 标量类型不在预检合同中");
    }
}

void CheckShape(std::string_view name, const ScanInfo& info, const std::array<std::size_t, 16>& counts)
{
    if (name == "AxisSpecification") {
        Require(info.count == 1 || info.axisStart < info.axisEnd, "声学 v2 声明轴端点无效");
    } else if (name == "SoundSpeedField") {
        // 网格可能排在速度之后；扫描完整消息后才按一维/二维合同判断。
        Require(info.ranges != 0 || !info.hasNonpositiveSpeed, "声学 v2 一维声速非正");
        RequireCapacity(
            info.depths <= kMaxSectionGridCells / std::max(std::size_t{1}, info.ranges), "声学 v2 声速场容量超限"
        );
        Require(
            info.depths >= 2 && info.elements == info.depths * std::max(std::size_t{1}, info.ranges),
            "声学 v2 声速场形状不一致"
        );
    } else if (name == "SoundField") {
        Require(info.ranges > 0, "声学 v2 声场距离轴缺失");
        RequireCapacity(info.depths <= kMaxSectionGridCells / info.ranges, "声学 v2 声场容量超限");
        Require(info.elements == info.ranges * info.depths, "声学 v2 声场形状不一致");
    } else if (name == "GridSpecification") {
        Require(info.ranges > 0 && info.depths > 0, "声学 v2 声明网格计数缺失");
        RequireCapacity(info.depths <= kMaxSectionGridCells / info.ranges, "声学 v2 声明网格容量超限");
    } else if (name == "VerticalArray") {
        Require(counts[0] > 0, "声学 v2 array 存在但实际阵元缺失");
    } else if (name == "BottomProfile" || name == "BathymetryProfile") {
        Require(
            info.elements > 0 && (info.ranges == 0 ? info.elements == 1 : info.elements == info.ranges),
            "声学 v2 沿程材料或地形形状不一致"
        );
    } else if (name == "Medium" && info.halfSpace) {
        Require(info.halfSpaceDepth == info.lastDepth, "声学 v2 半空间深度不等于已准备声速末层");
    } else if (name == "FieldResult") {
        Require(
            info.hasMinimum == (info.hasData && info.elements != 0) &&
                (!info.hasMinimum || info.minimum == info.dataMinimum),
            "声学 v2 统计 presence 或 minimum 与所附矩阵不一致"
        );
    } else if (name == "SectionResult") {
        Require(info.hasData && info.elements > 0 && info.hasDisplay, "声学 v2 实际断面成功结果缺少声场或显示统计");
    } else if (name == "CaseResult") {
        Require(counts[3] > 0, "声学 v2 工况有序方向结果缺失");
        Require(
            info.calculated ? info.noDataDirections == 0 : info.dataDirections == 0,
            "声学 v2 工况 outcome 与实际声场 presence 不一致"
        );
    } else if (name == "CalculationResult") {
        Require(counts[1] > 0, "声学 v2 完整工况结果为空");
    }
}

ScanInfo Scan(std::string_view bytes, const Descriptor& descriptor, DecodeBudget& budget, unsigned depth)
{
    Require(depth < 32 && descriptor.field_count() <= 16, "声学 v2 消息嵌套或预检字段数量超限");
    std::array<std::size_t, 16> counts{};
    std::array<double, 16> last{};
    std::array<bool, 16> hasLast{};
    std::uint64_t present = 0;
    std::uint64_t oneofs = 0;
    ScanInfo info;
    WireReader reader(bytes);
    WireField field;
    const auto& name = descriptor.name();
    while (reader.Next(field)) {
        const auto* known = descriptor.FindFieldByNumber(static_cast<int>(field.number));
        if (!known) {
            budget.Unknown(field.encodedSize);
            continue;
        }
        const auto index = static_cast<std::size_t>(known->index());
        const bool packed = known->is_repeated() && known->type() == FieldDescriptor::TYPE_DOUBLE && field.type == 2;
        Require(packed || field.type == ExpectedWireType(*known), "声学 v2 已知字段 wire type 不匹配");
        if (!known->is_repeated()) {
            const auto mask = std::uint64_t{1} << field.number;
            Require((present & mask) == 0, "声学 v2 singular 或 required 字段重复");
            present |= mask;
            if (known->containing_oneof()) {
                const auto oneof = std::uint64_t{1} << known->containing_oneof()->index();
                Require((oneofs & oneof) == 0, "声学 v2 oneof 内容重复");
                oneofs |= oneof;
            }
        }
        std::size_t amount = 1;
        if (packed) {
            Require(field.bytes.size() % sizeof(double) == 0, "声学 v2 packed double 长度不完整");
            amount = field.bytes.size() / sizeof(double);
        }
        if (known->is_repeated()) {
            RequireCapacity(amount <= RepeatedLimit(*known) - counts[index], "声学 v2 累计重复字段数量超限");
            counts[index] += amount;
            budget.Reserve(amount, RepeatedStorage(*known));
        }
        if (known->type() == FieldDescriptor::TYPE_MESSAGE) {
            const auto child = Scan(field.bytes, *known->message_type(), budget, depth + 1);
            if ((name == "SoundSpeedField" || name == "SoundField") && field.number == 1) {
                info.ranges = child.ranges;
                info.depths = child.depths;
                info.lastDepth = child.lastDepth;
            } else if (name == "GridSpecification") {
                if (field.number == 1) {
                    info.ranges = child.count;
                } else {
                    info.depths = child.count;
                }
            } else if (name == "Medium") {
                if (field.number == 1) {
                    info.lastDepth = child.lastDepth;
                } else if (field.number == 5) {
                    info.halfSpace = child.halfSpace;
                    info.halfSpaceDepth = child.halfSpaceDepth;
                }
            } else if (name == "FieldResult") {
                if (field.number == 1) {
                    info.hasData = true;
                    info.elements = child.elements;
                    info.dataMinimum = child.dataMinimum;
                    info.dataBytes = field.encodedSize;
                } else {
                    info.hasMinimum = child.hasMinimum;
                    info.minimum = child.minimum;
                    info.hasDisplay = child.hasDisplay;
                    info.display = child.display;
                }
            } else if (name == "SectionResult" && field.number == 4) {
                info.hasData = child.hasData;
                info.elements = child.elements;
                info.hasDisplay = child.hasDisplay;
            } else if (name == "Material" && field.number == 1) {
                Require(child.speed > 0, "声学 v2 压缩波速度非正");
            } else if (name == "SourceSummary" && field.number == 5) {
                Require(child.hasMinimum && child.hasDisplay, "声学 v2 裁前角色统计 presence 缺失");
            } else if (name == "DirectionResult" && field.number == 3) {
                info.dataBytes = child.dataBytes;
                info.hasData = child.hasData;
                info.hasDisplay = child.hasDisplay;
                info.display = child.display;
            } else if (name == "CaseResult" && field.number == 4) {
                if (child.hasData) {
                    Require(child.elements > 0 && child.hasDisplay, "声学 v2 已计算方向裁前角色摘要或显示统计缺失");
                    ++info.dataDirections;
                } else {
                    Require(child.elements == 0, "声学 v2 未计算方向不能包含求解摘要");
                    const double display = counts[index] == 1 ? 160.0 : 0.0;
                    Require(child.hasDisplay && child.display == display, "声学 v2 未计算方向没有保留原显示统计");
                    ++info.noDataDirections;
                }
            }
        } else if (known->type() == FieldDescriptor::TYPE_STRING) {
            const auto maximum = known->name() == "warnings" ? 1024U : 256U;
            CheckText(field.bytes, maximum);
            budget.Reserve(field.bytes.size() + 1, 1);
        } else if (known->is_repeated() && known->type() == FieldDescriptor::TYPE_DOUBLE) {
            const auto observe = [&](double value) {
                Require(std::isfinite(value), "声学 v2 数组包含非有限值");
                if (name == "SoundSpeedField") {
                    info.hasNonpositiveSpeed = info.hasNonpositiveSpeed || value <= 0;
                } else if (name == "BathymetryProfile" && field.number == 2) {
                    Require(value >= 0, "声学 v2 水深为负");
                }
                const bool axis = known->name() == "ranges" || (name == "Grid" && known->name() == "depths");
                Require(!axis || !hasLast[index] || last[index] < value, "声学 v2 实际轴不严格递增");
                last[index] = value;
                hasLast[index] = true;
                if (name == "SoundField") {
                    info.dataMinimum = std::min(info.dataMinimum, value);
                }
            };
            if (field.type == 1) {
                observe(DoubleValue(field.scalar));
            } else {
                for (std::size_t offset = 0; offset < field.bytes.size(); offset += sizeof(double)) {
                    std::uint64_t bits = 0;
                    for (unsigned byte = 0; byte < sizeof(double); ++byte) {
                        bits |= static_cast<std::uint64_t>(static_cast<unsigned char>(field.bytes[offset + byte]))
                                << (byte * 8U);
                    }
                    observe(DoubleValue(bits));
                }
            }
        } else {
            CheckScalar(*known, field);
            if (name == "AxisSpecification" && field.number == 3) {
                info.count = static_cast<std::size_t>(field.scalar);
            }
            if (name == "AxisSpecification" && field.number == 1) {
                info.axisStart = DoubleValue(field.scalar);
            }
            if (name == "AxisSpecification" && field.number == 2) {
                info.axisEnd = DoubleValue(field.scalar);
            }
            if (name == "WaveProperties" && field.number == 1) {
                info.speed = DoubleValue(field.scalar);
            }
            if (name == "BoundarySettings") {
                if (field.number == 2) {
                    info.halfSpace = field.scalar == v2::BOTTOM_TYPE_HALF_SPACE;
                } else if (field.number == 3) {
                    info.halfSpaceDepth = DoubleValue(field.scalar);
                }
            }
            if (name == "FieldStatistics" && field.number == 1) {
                info.hasMinimum = true;
                info.minimum = DoubleValue(field.scalar);
            }
            if (name == "FieldStatistics" && field.number == 2) {
                info.hasDisplay = true;
                info.display = DoubleValue(field.scalar);
            }
            if (name == "CaseResult" && field.number == 3) {
                info.calculated = field.scalar == v2::CASE_OUTCOME_CALCULATED;
            }
        }
    }
    Require((present & RequiredMask(name)) == RequiredMask(name), "声学 v2 缺少必需字段或显式零值 presence");
    if (name == "Grid") {
        info.ranges = counts[0];
        info.depths = counts[1];
        if (hasLast[1]) {
            info.lastDepth = last[1];
        }
    } else if (name == "SoundSpeedField" || name == "SoundField") {
        info.elements = counts[1];
    } else if (name == "BathymetryProfile" || name == "BottomProfile") {
        info.ranges = counts[0];
        info.elements = counts[1];
    } else if (name == "DirectionResult") {
        info.elements = counts[3];
    }
    if (name == "DirectionResult") {
        Require(info.dataBytes <= bytes.size(), "声学 v2 方向元数据线格式无效");
        RequireCapacity(
            bytes.size() - info.dataBytes <= kMaxCalculationSectionMetadataBytes, "声学 v2 方向元数据容量超限"
        );
    }
    CheckShape(name, info, counts);
    return info;
}
}  // namespace

std::string_view Preflight(
    std::string_view bytes, std::uint32_t expectedBody, const DecodeOptions& options, std::size_t rootStorage
)
{
    Require(!bytes.empty(), "声学 v2 正文为空");
    RequireCapacity(bytes.size() <= options.frameLimit, "声学 v2 正文超过字节上限");
    const auto receiveSize = options.receivedCapacity == 0 ? bytes.size() : options.receivedCapacity;
    RequireCapacity(receiveSize >= bytes.size(), "声学 v2 接收计费容量小于可见正文");
    DecodeBudget budget(receiveSize, rootStorage, options.memoryLimit);
    Scan(bytes, *v2::AcousticPayload::descriptor(), budget, 0);
    WireReader reader(bytes);
    WireField field;
    bool version = false;
    std::string_view body;
    while (reader.Next(field)) {
        if (field.number == 1) {
            Require(field.scalar == 2, "声学业务正文不是 v2");
            version = true;
        } else if (field.number == 10 || field.number == 11 || field.number == 12) {
            Require(field.number == expectedBody, "声学 v2 body 类型与操作不匹配");
            body = field.bytes;
        }
    }
    Require(version && !body.empty(), "声学 v2 版本或 body 缺失");
    return body;
}
}  // namespace dcp::acoustic::codec_detail
