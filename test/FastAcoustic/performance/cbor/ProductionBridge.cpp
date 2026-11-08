// 隔离性能桥：调用真实生产编码和reader，公共回填仍由两侧相同的测试目标完成。
#include "ProductionBridge.h"

#include <cmath>
#include <stdexcept>

#include "AcousticResultCbor.h"
#include "EventColumnNames.h"
#include "FastAcousticOutput.h"
#include "bhc_interface.h"

namespace cbor_probe {
namespace {
using namespace fast_acoustic_result;
void Need(bool ok)
{
    if (!ok)
        throw std::invalid_argument("生产结果与性能场景不一致");
}
Numeric Borrow(const NumericArray& a)
{
    return {a.tag, a.bytes};
}
const ResultPartView& Part(const ResultView& result, ResultKind kind)
{
    const auto* found = result.Find(kind);
    Need(found && found->status == ResultStatus::kAvailable);
    return *found;
}
const FastAcousticResultSelection& Selection(const std::string& scenario)
{
    static const FastAcousticResultSelection tl{RunMode::kCoherent, {ResultKind::kTl}};
    static const FastAcousticResultSelection multiple{
        RunMode::kCoherent, {ResultKind::kTl, ResultKind::kSourceFields, ResultKind::kCoordinates}
    };
    static const FastAcousticResultSelection rays{RunMode::kRay, {ResultKind::kRays}};
    static const FastAcousticResultSelection arrivals{RunMode::kArrivals, {ResultKind::kArrivals}};
    if (scenario == "tl")
        return tl;
    if (scenario == "multiple")
        return multiple;
    if (scenario == "rays")
        return rays;
    Need(scenario == "arrivals");
    return arrivals;
}
constexpr std::array<std::string_view, 6> kAxes{"sourceDepths", "receiverDepths", "receiverRanges",
                                                "launchAngles", "frequencies",    "weights"};
constexpr std::array<std::string_view, 15> kPointNames{"numTopBnc", "numBotBnc", "xR",    "xZ",      "tR",
                                                       "tZ",        "pR",        "pZ",    "qR",      "qZ",
                                                       "c",         "amp",       "phase", "tauReal", "tauImag"};
constexpr std::array<std::string_view, 10> kArrivalNames{"numTopBnc",    "numBotBnc",     "srcDeclAngle",
                                                         "srcAzimAngle", "rcvrDeclAngle", "rcvrAzimAngle",
                                                         "amplitude",    "phase",         "delayReal",
                                                         "delayImag"};
constexpr std::array<std::string_view, 3> kDescriptorNames{"sourceIndex", "angleIndex", "launchAngleDeg"};
template <std::size_t Size>
std::vector<Block> Blocks(
    const std::vector<RecordBlockView>& source, const std::array<std::string_view, Size>& names, bool arrival
)
{
    std::vector<Block> result;
    result.reserve(source.size());
    for (const auto& block : source) {
        Block target;
        target.count = block.count;
        target.columns.reserve(Size);
        for (std::size_t i = 0; i < Size; ++i) {
            const auto& column = block.Column(names[i]);
            std::uint64_t expected = 86;
            if (i < 2)
                expected = 78;
            else if (arrival && i < 8)
                expected = 85;
            Need(column.tag == expected);
            target.columns.push_back(Borrow(column));
        }
        result.push_back(std::move(target));
    }
    return result;
}
}  // namespace
std::string EncodeProductionEvent(
    const bhc_interface& native, std::size_t maxBytes, const std::function<void()>& checkpoint
)
{
    static const FastAcousticResultSelection selected{RunMode::kCoherentReverb, {ResultKind::kEvents}};
    return EncodeFastAcousticCbor(native, selected, {}, {maxBytes, checkpoint});
}
std::string EncodeProductionOther(
    const bhc_interface& native, const std::vector<double>& tl, const std::string& scenario, std::size_t maxBytes,
    const std::function<void()>& checkpoint
)
{
    return EncodeFastAcousticCbor(native, Selection(scenario), tl, {maxBytes, checkpoint});
}
EventView DecodeProductionEvent(std::string_view bytes)
{
    const auto decoded = fast_acoustic_result::Decode(bytes);
    const auto& part = Part(decoded, ResultKind::kEvents);
    EventView result;
    result.count = part.count;
    result.blocks.reserve(part.blocks.size());
    for (const auto& block : part.blocks) {
        EventBlock target;
        target.count = block.count;
        for (std::size_t i = 0; i < kEventColumnNames.size(); ++i) {
            const auto& column = block.Column(kEventColumnNames[i]);
            Need(column.tag == kEventColumnTags[i]);
            target.columns[i] = column.bytes;
        }
        result.blocks.push_back(target);
    }
    for (const auto& ends : part.groupEnds)
        result.ends.push_back(ends.bytes);
    return result;
}
View DecodeProductionOther(std::string_view bytes, const std::string& scenario)
{
    const auto decoded = fast_acoustic_result::Decode(bytes);
    View result;
    if (scenario == "tl" || scenario == "multiple") {
        const auto& tl = Part(decoded, ResultKind::kTl);
        result.arrays.push_back(Borrow(tl.values));
        result.meta.insert(result.meta.end(), tl.shape.begin(), tl.shape.end());
        if (scenario == "multiple") {
            const auto& fields = Part(decoded, ResultKind::kSourceFields);
            Need(fields.phaseAvailable);
            result.arrays.push_back(Borrow(fields.values));
            result.meta.insert(result.meta.end(), fields.shape.begin(), fields.shape.end());
            const auto& coords = Part(decoded, ResultKind::kCoordinates);
            for (auto name : kAxes) {
                const auto& axis = coords.Coordinate(name);
                for (std::size_t i = 0; i < axis.Size(); ++i)
                    Need(std::isfinite(axis.Read<double>(i)));
                result.arrays.push_back(Borrow(axis));
                result.meta.push_back(axis.Size());
            }
        }
    } else {
        const bool arrival = scenario == "arrivals";
        const auto& part = Part(decoded, arrival ? ResultKind::kArrivals : ResultKind::kRays);
        if (arrival) {
            result.meta = part.shape;
            result.blocks = Blocks(part.blocks, kArrivalNames, true);
        } else {
            result.meta = {part.sourceCount, part.groupCount};
            result.descriptors = Blocks(part.descriptorBlocks, kDescriptorNames, false);
            for (const auto& block : part.descriptorBlocks)
                for (std::size_t i = 0; i < block.count; ++i) {
                    const auto source = block.Column("sourceIndex").Read<std::int32_t>(i);
                    const auto angle = block.Column("angleIndex").Read<std::int32_t>(i);
                    Need(
                        source >= 0 && static_cast<std::uint32_t>(source) < part.sourceCount && angle >= 0 &&
                        std::isfinite(block.Column("launchAngleDeg").Read<double>(i))
                    );
                }
            result.blocks = Blocks(part.pointBlocks, kPointNames, false);
        }
        for (const auto& ends : part.groupEnds)
            result.ends.push_back(ends.bytes);
    }
    return result;
}
}  // namespace cbor_probe
