#include "AcousticResultCbor.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

#include <tinycbor/cbor.h>

namespace fast_acoustic_result {
namespace {
void Require(bool valid, const char* message)
{
    if (!valid)
        throw std::invalid_argument(message);
}
void Check(CborError error)
{
    if (error)
        throw std::invalid_argument(std::string("声学CBOR正文错误：") + cbor_error_string(error));
}
using Members = std::vector<std::pair<std::string_view, CborValue>>;
std::string_view Text(CborValue& value)
{
    Require(cbor_value_is_text_string(&value) && cbor_value_is_length_known(&value), "声学CBOR要求定长文本");
    const char* data;
    std::size_t size = 0;
    CborValue next;
    Check(cbor_value_begin_string_iteration(&value));
    Check(cbor_value_get_text_string_chunk(&value, &data, &size, &next));
    Require(cbor_value_string_iteration_at_end(&next), "声学CBOR文本不允许不定长分块");
    Check(cbor_value_finish_string_iteration(&next));
    value = next;
    return {data, size};
}
Members Map(CborValue value)
{
    Require(cbor_value_is_map(&value), "声学CBOR要求对象");
    std::size_t size = 0;
    Check(cbor_value_get_map_length(&value, &size));
    Require(size <= 64, "声学CBOR对象字段数超过profile");
    Members result;
    result.reserve(size);
    CborValue it;
    Check(cbor_value_enter_container(&value, &it));
    while (!cbor_value_at_end(&it)) {
        auto key = Text(it);
        Require(
            std::none_of(result.begin(), result.end(), [&](const auto& e) { return e.first == key; }),
            "声学CBOR重复字段"
        );
        result.emplace_back(key, it);
        Check(cbor_value_skip_tag(&it));
        Check(cbor_value_advance(&it));
    }
    Check(cbor_value_leave_container(&value, &it));
    return result;
}
const CborValue& Get(const Members& fields, std::string_view name)
{
    auto it = std::find_if(fields.begin(), fields.end(), [&](const auto& e) { return e.first == name; });
    Require(it != fields.end(), "声学CBOR缺少必需字段");
    return it->second;
}
std::uint32_t Uint(CborValue value)
{
    Require(cbor_value_is_unsigned_integer(&value), "声学CBOR要求非负整数");
    std::uint64_t n = 0;
    Check(cbor_value_get_uint64(&value, &n));
    Require(n <= std::numeric_limits<std::uint32_t>::max(), "声学CBOR计数超过uint32");
    return n;
}
NumericArray Numeric(CborValue value)
{
    Require(cbor_value_is_tag(&value), "声学CBOR数值标签缺失");
    CborTag tag = 0;
    Check(cbor_value_get_tag(&value, &tag));
    Check(cbor_value_advance_fixed(&value));
    Require(
        cbor_value_is_byte_string(&value) && cbor_value_is_length_known(&value), "声学CBOR数值载荷必须为定长字节串"
    );
    const std::uint8_t* data;
    std::size_t size = 0;
    CborValue next;
    Check(cbor_value_begin_string_iteration(&value));
    Check(cbor_value_get_byte_string_chunk(&value, &data, &size, &next));
    Require(cbor_value_string_iteration_at_end(&next), "声学CBOR数值载荷不允许不定长分块");
    Check(cbor_value_finish_string_iteration(&next));
    NumericArray result{tag, {reinterpret_cast<const char*>(data), size}};
    Require(size % result.Width() == 0, "声学CBOR数值载荷长度不匹配标签");
    return result;
}
std::vector<CborValue> Array(CborValue value)
{
    Require(cbor_value_is_array(&value), "声学CBOR要求数组");
    std::size_t size = 0;
    Check(cbor_value_get_array_length(&value, &size));
    // 每个元素至少占一个正文byte；库在推进时检查实际剩余输入，不按声明长度预分配。
    std::vector<CborValue> result;
    CborValue it;
    Check(cbor_value_enter_container(&value, &it));
    while (!cbor_value_at_end(&it)) {
        result.push_back(it);
        Check(cbor_value_skip_tag(&it));
        Check(cbor_value_advance(&it));
    }
    Check(cbor_value_leave_container(&value, &it));
    return result;
}
std::uint64_t Shape(ResultPartView& part, const Members& fields, std::size_t rank)
{
    auto dims = Array(Get(fields, "shape"));
    Require(dims.size() == rank, "声学CBOR维度数量错误");
    std::uint64_t cells = 1;
    for (auto d : dims) {
        auto n = Uint(d);
        Require(n > 0 && cells <= kMaxResultBytes / n, "声学CBOR维度无效或超额");
        part.shape.push_back(n);
        cells *= n;
    }
    return cells;
}
std::vector<RecordBlockView> Blocks(const CborValue& value, std::size_t expectedColumns)
{
    std::vector<RecordBlockView> blocks;
    for (auto block : Array(value)) {
        auto members = Map(block);
        Require(members.size() == expectedColumns, "声学CBOR记录列数量错误");
        RecordBlockView view;
        view.columns.reserve(members.size());
        for (const auto& [name, data] : members) {
            auto numbers = Numeric(data);
            if (view.columns.empty())
                view.count = numbers.Size();
            Require(numbers.Size() == view.count, "声学CBOR记录列长度不一致");
            view.columns.push_back({name, numbers});
        }
        Require(view.count > 0 && view.count <= 4096, "声学CBOR记录块长度超出profile");
        blocks.push_back(std::move(view));
    }
    return blocks;
}
std::uint64_t Count(const std::vector<RecordBlockView>& blocks)
{
    std::uint64_t result = 0;
    for (const auto& b : blocks)
        result += b.count;
    return result;
}
void Ends(ResultPartView& part, const Members& fields)
{
    std::uint32_t previous = 0;
    for (auto value : Array(Get(fields, "groupEnds"))) {
        auto chunk = Numeric(value);
        Require(chunk.tag == 70 && chunk.Size() > 0 && chunk.Size() <= 4096, "声学CBOR分组终点类型或块长错误");
        for (std::size_t i = 0; i < chunk.Size(); ++i) {
            auto n = chunk.Read<std::uint32_t>(i);
            Require(n >= previous, "声学CBOR分组终点非单调");
            previous = n;
        }
        Require(chunk.Size() <= std::numeric_limits<std::uint32_t>::max() - part.groupCount, "声学CBOR分组数溢出");
        part.groupCount += chunk.Size();
        part.groupEnds.push_back(chunk);
    }
    Require(previous == part.count, "声学CBOR分组终点与记录总数不一致");
}
ResultPartView Part(std::string_view name, CborValue value)
{
    ResultPartView part;
    part.kind = ReadKind(name);
    auto end = value;
    const auto* begin = cbor_value_get_next_byte(&value);
    Check(cbor_value_advance(&end));
    part.body = {
        reinterpret_cast<const char*>(begin), static_cast<std::size_t>(cbor_value_get_next_byte(&end) - begin)
    };
    auto fields = Map(value);
    auto statusValue = Get(fields, "status");
    auto status = Text(statusValue);
    if (status == "available")
        part.status = ResultStatus::kAvailable;
    else if (status == "not_computed")
        part.status = ResultStatus::kNotComputed;
    else if (status == "not_retained")
        part.status = ResultStatus::kNotRetained;
    else
        throw std::invalid_argument("声学CBOR结果状态未知");
    if (part.status != ResultStatus::kAvailable) {
        Require(fields.size() == 1, "声学CBOR不可用结果不能携带数据");
        return part;
    }
    switch (part.kind) {
        case ResultKind::kTl:
        case ResultKind::kBroadbandIntensity:
        case ResultKind::kSourceFields:
        case ResultKind::kArrayField: {
            const bool source = part.kind == ResultKind::kSourceFields;
            const bool complex = source || part.kind == ResultKind::kArrayField;
            std::size_t rank = 2;
            if (source)
                rank = 5;
            else if (complex)
                rank = 3;
            auto scalars = Shape(part, fields, rank);
            if (complex)
                Require(part.shape.back() == 2, "声学CBOR复数末维必须为real/imag");
            part.values = Numeric(Get(fields, "values"));
            const auto expectedValueTag = part.kind == ResultKind::kTl ? 86U : 85U;
            Require(
                part.values.tag == expectedValueTag && part.values.Size() == scalars,
                "声学CBOR数值类型或维度与载荷不一致"
            );
            part.count = complex ? scalars / 2 : scalars;
            if (source) {
                part.frequencyCount = part.shape[0];
                part.sourceCount = part.shape[1];
            }
            if (complex) {
                auto flag = Get(fields, "phaseAvailable");
                Require(cbor_value_is_boolean(&flag), "声学CBOR相位状态要求布尔");
                Check(cbor_value_get_boolean(&flag, &part.phaseAvailable));
            }
            if (part.kind == ResultKind::kTl)
                for (std::size_t i = 0; i < part.values.Size(); ++i)
                    Require(std::isfinite(part.values.Read<double>(i)), "声学CBOR TL含非有限值");
            break;
        }
        case ResultKind::kCoordinates: {
            for (auto key :
                 {"sourceDepths", "receiverDepths", "receiverRanges", "launchAngles", "frequencies", "weights"}) {
                auto data = Numeric(Get(fields, key));
                Require(data.tag == 86, "声学CBOR坐标要求float64");
                part.count += data.Size();
                part.coordinates.push_back({key, data});
            }
            Require(
                part.Coordinate("frequencies").Size() == part.Coordinate("weights").Size(), "声学CBOR频率和权重长度不同"
            );
            part.sourceCount = part.Coordinate("sourceDepths").Size();
            part.frequencyCount = part.Coordinate("frequencies").Size();
            break;
        }
        case ResultKind::kRays:
        case ResultKind::kEigenRays: {
            const bool rays = part.kind == ResultKind::kRays;
            if (rays) {
                part.sourceCount = Uint(Get(fields, "sourceCount"));
                Require(part.sourceCount > 0, "声学CBOR实际源数必须为正");
            }
            part.descriptorBlocks = Blocks(Get(fields, "descriptorBlocks"), rays ? 3 : 1);
            part.pointBlocks = Blocks(Get(fields, "pointBlocks"), 15);
            part.count = Count(part.pointBlocks);
            Ends(part, fields);
            Require(Count(part.descriptorBlocks) == part.groupCount, "声学CBOR轨迹描述符与终点数量不匹配");
            break;
        }
        case ResultKind::kArrivals:
        case ResultKind::kEvents:
        case ResultKind::kCollisions:
        case ResultKind::kArrayWeights: {
            std::size_t columns = 40;
            if (part.kind == ResultKind::kArrivals)
                columns = 10;
            else if (part.kind == ResultKind::kCollisions)
                columns = 5;
            else if (part.kind == ResultKind::kArrayWeights)
                columns = 6;
            part.blocks = Blocks(Get(fields, "blocks"), columns);
            part.count = Count(part.blocks);
            Ends(part, fields);
            if (part.kind == ResultKind::kArrivals) {
                auto cells = Shape(part, fields, 3);
                part.sourceCount = part.shape[0];
                Require(cells == part.groupCount, "声学CBOR到达接收网格与组数不匹配");
            }
            if (part.kind == ResultKind::kArrayWeights)
                part.frequencyCount = part.groupCount;
            break;
        }
    }
    return part;
}
}  // namespace

std::size_t NumericArray::Width() const
{
    switch (tag) {
        case 64:
            return 1;
        case 70:
        case 78:
        case 85:
            return 4;
        case 86:
            return 8;
        default:
            throw std::invalid_argument("声学CBOR数值标签不在profile中");
    }
}
double NumericArray::Number(std::size_t index) const
{
    switch (tag) {
        case 64:
            return Read<std::uint8_t>(index);
        case 70:
            return Read<std::uint32_t>(index);
        case 78:
            return Read<std::int32_t>(index);
        case 85:
            return Read<float>(index);
        case 86:
            return Read<double>(index);
        default:
            throw std::invalid_argument("声学CBOR数值标签不在profile中");
    }
}
const NumericArray& RecordBlockView::Column(std::string_view name) const
{
    auto it = std::find_if(columns.begin(), columns.end(), [&](const auto& c) { return c.name == name; });
    if (it == columns.end())
        throw std::invalid_argument("声学CBOR缺少所需记录列");
    return it->values;
}
std::uint32_t ResultPartView::EndAt(std::size_t group) const
{
    for (const auto& chunk : groupEnds) {
        if (group < chunk.Size())
            return chunk.Read<std::uint32_t>(group);
        group -= chunk.Size();
    }
    throw std::invalid_argument("声学CBOR分组索引越界");
}
const NumericArray& ResultPartView::Coordinate(std::string_view name) const
{
    auto it = std::find_if(coordinates.begin(), coordinates.end(), [&](const auto& c) { return c.name == name; });
    if (it == coordinates.end())
        throw std::invalid_argument("声学CBOR缺少所需坐标");
    return it->values;
}
const ResultPartView* ResultView::Find(ResultKind kind) const noexcept
{
    for (const auto& p : parts)
        if (p.kind == kind)
            return &p;
    return nullptr;
}
ResultView Decode(std::string_view bytes)
{
    Require(!bytes.empty() && bytes.size() <= kMaxResultBytes, "声学CBOR正文为空或超额");
    CborParser parser;
    CborValue root;
    Check(cbor_parser_init(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), 0, &parser, &root));
    // TinyCBOR0.6的排序掩码包含定长位；定长规则由各容器/载荷读取API独立保证。
    Check(cbor_value_validate(&root, CborValidateUtf8 | CborValidateMapKeysAreString | CborValidateNoUndefined));
    auto final = root;
    Check(cbor_value_advance(&final));
    Require(
        cbor_value_get_next_byte(&final) == reinterpret_cast<const std::uint8_t*>(bytes.data() + bytes.size()),
        "声学CBOR有尾随字节"
    );
    auto fields = Map(root);
    Require(fields.size() == 3, "声学CBOR根对象字段数错误");
    auto profile = Get(fields, "format");
    Require(Text(profile) == "acoustic_cbor_v1", "声学CBOR profile错误");
    ResultView result;
    auto mode = Get(fields, "runType");
    result.runType = Text(mode);
    static_cast<void>(ReadMode(result.runType));
    auto parts = Map(Get(fields, "parts"));
    Require(!parts.empty() && parts.size() <= 11, "声学CBOR结果集合为空或过长");
    result.parts.reserve(parts.size());
    for (const auto& [name, value] : parts)
        result.parts.push_back(Part(name, value));
    return result;
}
}  // namespace fast_acoustic_result
