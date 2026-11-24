#include "FastAcousticOutput.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <complex>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "CborWriter.h"
#include "FastAcousticInternal.h"
#include "ThreadPool.h"
#include "bhc_interface.h"
#include "src/algorithm/boundry.h"

namespace {
namespace result = fast_acoustic_result;
using result::CborWriter;
using result::ResultKind;
using result::ResultStatus;
using result::RunMode;
constexpr std::size_t kBlockSize = 4096;

void Checkpoint(const FastAcousticOutputOptions& options)
{
    if (options.checkpoint)
        options.checkpoint();
}

template <typename TRow>
struct RowBlock
{
    std::array<const TRow*, kBlockSize> rows;
    std::size_t size = 0;
};

// 每次只收集一列，字段名称与读取表达式在对应输出函数中维护一次。
template <typename TRow, typename TRead>
void Column(CborWriter& writer, CborEncoder& map, std::string_view name, const RowBlock<TRow>& block, TRead read)
{
    using TValue = std::decay_t<decltype(read(*block.rows[0]))>;
    std::array<TValue, kBlockSize> values;
    for (std::size_t i = 0; i < block.size; ++i)
        values[i] = read(*block.rows[i]);
    writer.Text(map, name);
    writer.Typed(map, values.data(), block.size);
}

bool MediumAvailable(const ReverbRayEvent& event, const parameters& params)
{
    if (event.boundaryType != 'S' && event.boundaryType != 'B')
        return false;
    const bool top = event.boundaryType == 'S';
    const auto condition = top ? params.Bdry->Top.HS.BC : params.Bdry->Bot.HS.BC;
    const bool medium = condition == BC_Mode::MODE_A_Half_space || condition == BC_Mode::MODE_G_Grain;
    return medium && (params.hfmReverbOutput || is_Long(top ? params.atiType : params.btyType));
}

void WriteColumns(CborWriter& writer, CborEncoder& parent, const RowBlock<Ray2DPoint>& block, const parameters&)
{
    auto map = writer.Map(parent, 15);
    Column(writer, map, "numTopBnc", block, [](const Ray2DPoint& p) { return p.NumTopBnc; });
    Column(writer, map, "numBotBnc", block, [](const Ray2DPoint& p) { return p.NumBotBnc; });
    Column(writer, map, "xR", block, [](const Ray2DPoint& p) { return p.x.x(); });
    Column(writer, map, "xZ", block, [](const Ray2DPoint& p) { return p.x.y(); });
    Column(writer, map, "tR", block, [](const Ray2DPoint& p) { return p.t.x(); });
    Column(writer, map, "tZ", block, [](const Ray2DPoint& p) { return p.t.y(); });
    Column(writer, map, "pR", block, [](const Ray2DPoint& p) { return p.p.x(); });
    Column(writer, map, "pZ", block, [](const Ray2DPoint& p) { return p.p.y(); });
    Column(writer, map, "qR", block, [](const Ray2DPoint& p) { return p.q.x(); });
    Column(writer, map, "qZ", block, [](const Ray2DPoint& p) { return p.q.y(); });
    Column(writer, map, "c", block, [](const Ray2DPoint& p) { return p.c; });
    Column(writer, map, "amp", block, [](const Ray2DPoint& p) { return p.Amp; });
    Column(writer, map, "phase", block, [](const Ray2DPoint& p) { return p.Phase; });
    Column(writer, map, "tauReal", block, [](const Ray2DPoint& p) { return p.tau.real(); });
    Column(writer, map, "tauImag", block, [](const Ray2DPoint& p) { return p.tau.imag(); });
    writer.End(parent, map);
}

void WriteColumns(CborWriter& writer, CborEncoder& parent, const RowBlock<Arrival>& block, const parameters&)
{
    auto map = writer.Map(parent, 10);
    Column(writer, map, "numTopBnc", block, [](const Arrival& p) { return p.NTopBnc; });
    Column(writer, map, "numBotBnc", block, [](const Arrival& p) { return p.NBotBnc; });
    Column(writer, map, "srcDeclAngle", block, [](const Arrival& p) { return p.SrcDeclAngle; });
    Column(writer, map, "srcAzimAngle", block, [](const Arrival& p) { return p.SrcAzimAngle; });
    Column(writer, map, "rcvrDeclAngle", block, [](const Arrival& p) { return p.RcvrDeclAngle; });
    Column(writer, map, "rcvrAzimAngle", block, [](const Arrival& p) { return p.RcvrAzimAngle; });
    Column(writer, map, "amplitude", block, [](const Arrival& p) { return p.A; });
    Column(writer, map, "phase", block, [](const Arrival& p) { return p.Phase; });
    Column(writer, map, "delayReal", block, [](const Arrival& p) { return p.delay.real(); });
    Column(writer, map, "delayImag", block, [](const Arrival& p) { return p.delay.imag(); });
    writer.End(parent, map);
}

void WriteColumns(CborWriter& writer, CborEncoder& parent, const RowBlock<TxArrayElement>& block, const parameters&)
{
    auto map = writer.Map(parent, 6);
    Column(writer, map, "depth", block, [](const TxArrayElement& p) { return p.depth; });
    Column(writer, map, "amplitude", block, [](const TxArrayElement& p) { return p.amplitude; });
    Column(writer, map, "phaseRad", block, [](const TxArrayElement& p) { return p.phaseRad; });
    Column(writer, map, "soundSpeed", block, [](const TxArrayElement& p) { return p.soundSpeed; });
    Column(writer, map, "weightReal", block, [](const TxArrayElement& p) { return p.weight.real(); });
    Column(writer, map, "weightImag", block, [](const TxArrayElement& p) { return p.weight.imag(); });
    writer.End(parent, map);
}

void WriteColumns(CborWriter& writer, CborEncoder& parent, const RowBlock<RayCollison>& block, const parameters&)
{
    auto map = writer.Map(parent, 5);
    Column(writer, map, "numBotBnc", block, [](const RayCollison& p) { return p.NumBotBnc; });
    Column(writer, map, "x1", block, [](const RayCollison& p) { return p.x1; });
    Column(writer, map, "z1", block, [](const RayCollison& p) { return p.z1; });
    Column(writer, map, "x2", block, [](const RayCollison& p) { return p.x2; });
    Column(writer, map, "z2", block, [](const RayCollison& p) { return p.z2; });
    writer.End(parent, map);
}

void WriteColumns(
    CborWriter& writer, CborEncoder& parent, const RowBlock<ReverbRayEvent>& block, const parameters& params
)
{
    auto map = writer.Map(parent, 40);
    Column(writer, map, "rayId", block, [](const ReverbRayEvent& p) { return p.rayId; });
    Column(writer, map, "eventIndex", block, [](const ReverbRayEvent& p) { return p.eventIndex; });
    Column(writer, map, "sourceIndex", block, [](const ReverbRayEvent& p) { return p.sourceIndex; });
    Column(writer, map, "frequencyIndex", block, [&params](const ReverbRayEvent& p) {
        return params.hfmReverbOutput ? p.frequencyIndex : -1;
    });
    Column(writer, map, "numTopBncBefore", block, [](const ReverbRayEvent& p) { return p.numTopBncBefore; });
    Column(writer, map, "numBotBncBefore", block, [](const ReverbRayEvent& p) { return p.numBotBncBefore; });
    Column(writer, map, "numTopBncAfter", block, [](const ReverbRayEvent& p) { return p.numTopBncAfter; });
    Column(writer, map, "numBotBncAfter", block, [](const ReverbRayEvent& p) { return p.numBotBncAfter; });
    Column(writer, map, "boundaryType", block, [](const ReverbRayEvent& p) {
        return static_cast<std::uint8_t>(p.boundaryType);
    });
    Column(writer, map, "source", block, [](const ReverbRayEvent& p) -> std::int32_t {
        switch (p.source) {
            case ReverbEventSource::MODE_NONE:
                return 0;
            case ReverbEventSource::MODE_RAY:
                return 1;
            case ReverbEventSource::MODE_TL:
                return 2;
        }
        return 0;
    });
    Column(writer, map, "frequencyHz", block, [](const ReverbRayEvent& p) { return p.frequencyHz; });
    Column(writer, map, "launchAngleDeg", block, [](const ReverbRayEvent& p) { return p.launchAngleDeg; });
    Column(writer, map, "rangeM", block, [](const ReverbRayEvent& p) { return p.rangeM; });
    Column(writer, map, "depthM", block, [](const ReverbRayEvent& p) { return p.depthM; });
    Column(writer, map, "travelTimeS", block, [](const ReverbRayEvent& p) { return p.travelTimeS; });
    Column(writer, map, "pathLengthM", block, [](const ReverbRayEvent& p) { return p.pathLengthM; });
    Column(writer, map, "grazingAngleDeg", block, [](const ReverbRayEvent& p) { return p.grazingAngleDeg; });
    Column(writer, map, "ampBefore", block, [](const ReverbRayEvent& p) { return p.ampBefore; });
    Column(writer, map, "ampAfter", block, [](const ReverbRayEvent& p) { return p.ampAfter; });
    Column(writer, map, "oneWayTLDb", block, [](const ReverbRayEvent& p) { return p.oneWayTLDb; });
    Column(writer, map, "reflectionLossDb", block, [](const ReverbRayEvent& p) { return p.reflectionLossDb; });
    Column(writer, map, "phaseBeforeRad", block, [](const ReverbRayEvent& p) { return p.phaseBeforeRad; });
    Column(writer, map, "phaseAfterRad", block, [](const ReverbRayEvent& p) { return p.phaseAfterRad; });
    Column(writer, map, "incidentDirR", block, [](const ReverbRayEvent& p) { return p.incidentDirR; });
    Column(writer, map, "incidentDirZ", block, [](const ReverbRayEvent& p) { return p.incidentDirZ; });
    Column(writer, map, "normalR", block, [](const ReverbRayEvent& p) { return p.normalR; });
    Column(writer, map, "normalZ", block, [](const ReverbRayEvent& p) { return p.normalZ; });
    Column(writer, map, "tangentR", block, [](const ReverbRayEvent& p) { return p.tangentR; });
    Column(writer, map, "tangentZ", block, [](const ReverbRayEvent& p) { return p.tangentZ; });
    Column(writer, map, "cLocalMps", block, [](const ReverbRayEvent& p) { return p.cLocalMps; });
    Column(writer, map, "boundaryMediumValid", block, [&params](const ReverbRayEvent& p) {
        return static_cast<std::uint8_t>(MediumAvailable(p, params));
    });
    Column(writer, map, "boundaryCpMps", block, [&params](const ReverbRayEvent& p) {
        return MediumAvailable(p, params) ? p.boundaryCpMps : std::numeric_limits<double>::quiet_NaN();
    });
    Column(writer, map, "boundaryCsMps", block, [&params](const ReverbRayEvent& p) {
        return MediumAvailable(p, params) ? p.boundaryCsMps : std::numeric_limits<double>::quiet_NaN();
    });
    Column(writer, map, "boundaryRho", block, [&params](const ReverbRayEvent& p) {
        return MediumAvailable(p, params) ? p.boundaryRho : std::numeric_limits<double>::quiet_NaN();
    });
    Column(writer, map, "rayPNorm", block, [](const ReverbRayEvent& p) { return p.rayPNorm; });
    Column(writer, map, "rayQNorm", block, [](const ReverbRayEvent& p) { return p.rayQNorm; });
    Column(writer, map, "rayP1", block, [](const ReverbRayEvent& p) { return p.rayP1; });
    Column(writer, map, "rayP2", block, [](const ReverbRayEvent& p) { return p.rayP2; });
    Column(writer, map, "rayQ1", block, [](const ReverbRayEvent& p) { return p.rayQ1; });
    Column(writer, map, "rayQ2", block, [](const ReverbRayEvent& p) { return p.rayQ2; });
    writer.End(parent, map);
}

// 只暂存4096个原核借用指针，可跨组组成列块，不建立中间Record或全量列。
template <typename TRow, typename TEnumerate>
void Blocks(CborWriter& writer, CborEncoder& parent, std::size_t count, const parameters& params, TEnumerate enumerate)
{
    writer.ReserveAdditional(count * sizeof(TRow) + ((count + kBlockSize - 1) / kBlockSize) * 1024);
    auto blocks = writer.Array(parent, (count + kBlockSize - 1) / kBlockSize);
    RowBlock<TRow> block;
    const auto append = [&](const TRow& row) {
        block.rows[block.size++] = &row;
        if (block.size == kBlockSize) {
            WriteColumns(writer, blocks, block, params);
            block.size = 0;
        }
    };
    enumerate(append);
    if (block.size)
        WriteColumns(writer, blocks, block, params);
    writer.End(parent, blocks);
}

template <typename TCount>
void Ends(CborWriter& writer, CborEncoder& parent, std::size_t groupCount, TCount count)
{
    writer.Text(parent, "groupEnds");
    writer.ReserveAdditional(groupCount * sizeof(std::uint32_t) + 64);
    auto chunks = writer.Array(parent, (groupCount + kBlockSize - 1) / kBlockSize);
    std::array<std::uint32_t, kBlockSize> values;
    std::size_t used = 0;
    std::uint32_t end = 0;
    for (std::size_t i = 0; i < groupCount; ++i) {
        end += count(i);
        values[used++] = end;
        if (used == kBlockSize) {
            writer.Typed(chunks, values.data(), used);
            used = 0;
        }
    }
    if (used)
        writer.Typed(chunks, values.data(), used);
    writer.End(parent, chunks);
}

template <typename TRow>
void Groups(
    CborWriter& writer, CborEncoder& part, const std::vector<std::vector<TRow>>& groups, const parameters& params
)
{
    std::size_t count = 0;
    for (const auto& group : groups)
        count += group.size();
    writer.Text(part, "blocks");
    Blocks<TRow>(writer, part, count, params, [&](const auto& append) {
        for (const auto& group : groups)
            for (const auto& row : group)
                append(row);
    });
    Ends(writer, part, groups.size(), [&](std::size_t i) { return groups[i].size(); });
}

void Shape(CborWriter& writer, CborEncoder& part, std::initializer_list<std::uint32_t> shape)
{
    writer.Text(part, "shape");
    auto dimensions = writer.Array(part, shape.size());
    for (auto count : shape)
        writer.UInt(dimensions, count);
    writer.End(part, dimensions);
}

bool HasTlEvents(RunMode mode)
{
    return mode == RunMode::kCoherentReverb || mode == RunMode::kIncoherentReverb ||
           mode == RunMode::kSemiCoherentReverb;
}
const std::vector<std::vector<ReverbRayEvent>>& EventGroups(const bhc_interface& native, RunMode mode)
{
    const auto& output = native.getOutput_const();
    return HasTlEvents(mode) ? output.allReverbEventsFromTL : output.allReverbEventsFromRay;
}
const std::vector<TxArrayElement>& Weights(const bhc_interface& native, std::uint32_t frequency)
{
    const auto& output = native.getOutput_const();
    if (native.getParams_const().freqinfo->Nfreq > 1)
        return output.txArrayElementsByFrequency[frequency];
    return output.txArrayElements;
}
ResultStatus Availability(ResultKind kind, const bhc_interface& native)
{
    const auto& params = native.getParams_const();
    if (kind == ResultKind::kSourceFields && params.freqinfo->Nfreq > 1 && !params.txVerticalArray.enable)
        return ResultStatus::kNotRetained;
    if ((kind == ResultKind::kArrayField || kind == ResultKind::kArrayWeights) && !params.txVerticalArray.enable)
        return ResultStatus::kNotComputed;
    return ResultStatus::kAvailable;
}
std::string_view StatusName(ResultStatus status)
{
    switch (status) {
        case ResultStatus::kAvailable:
            return "available";
        case ResultStatus::kNotComputed:
            return "not_computed";
        case ResultStatus::kNotRetained:
            return "not_retained";
    }
    throw std::logic_error("未知声学结果状态");
}

void Rays(CborWriter& writer, CborEncoder& part, const bhc_interface& native, ResultKind kind)
{
    const auto& params = native.getParams_const();
    const auto& output = native.getOutput_const();
    const bool ordinary = kind == ResultKind::kRays;
    const auto& info = ordinary ? output.rayInfo : *output.eigenInfo.eigenRayInfo;
    if (ordinary) {
        writer.Text(part, "sourceCount");
        writer.UInt(part, params.Pos->NSz);
    }
    writer.Text(part, "descriptorBlocks");
    auto descriptors = writer.Array(part, (info.NRays + kBlockSize - 1) / kBlockSize);
    for (std::size_t begin = 0; begin < static_cast<std::size_t>(info.NRays); begin += kBlockSize) {
        const auto count = std::min(kBlockSize, static_cast<std::size_t>(info.NRays) - begin);
        std::array<std::int32_t, kBlockSize> sources, angles;
        std::array<double, kBlockSize> launch;
        for (std::size_t i = 0; i < count; ++i) {
            if (ordinary) {
                sources[i] = (begin + i) / params.Angles->Nalpha;
                angles[i] = (begin + i) % params.Angles->Nalpha;
            }
            launch[i] = info.rayResult[begin + i].SrcDeclAngle;
        }
        const auto descriptorFieldCount = ordinary ? 3 : 1;
        auto map = writer.Map(descriptors, descriptorFieldCount);
        if (ordinary) {
            writer.Text(map, "sourceIndex");
            writer.Typed(map, sources.data(), count);
            writer.Text(map, "angleIndex");
            writer.Typed(map, angles.data(), count);
        }
        writer.Text(map, "launchAngleDeg");
        writer.Typed(map, launch.data(), count);
        writer.End(descriptors, map);
    }
    writer.End(part, descriptors);
    std::size_t points = 0;
    for (int i = 0; i < info.NRays; ++i)
        points += info.rayResult[i].Nsteps;
    writer.Text(part, "pointBlocks");
    Blocks<Ray2DPoint>(writer, part, points, params, [&](const auto& append) {
        for (int i = 0; i < info.NRays; ++i)
            for (int p = 0; p < info.rayResult[i].Nsteps; ++p)
                append(info.rayResult[i].Ray[p]);
    });
    Ends(writer, part, info.NRays, [&](std::size_t i) { return info.rayResult[i].Nsteps; });
}
}  // namespace

FastAcousticResultSelection SelectResultParts(const nlohmann::json& input, std::uint32_t frequencyCount)
{
    if (input.contains("ResultFormat"))
        throw std::invalid_argument("ResultFormat已移除，本操作仅支持CBOR结果");
    FastAcousticResultSelection selection;
    selection.mode = result::ReadMode(input.value("RunType", std::string("Coherent")));
    if (frequencyCount > 1 && static_cast<unsigned>(selection.mode) > 3)
        throw std::invalid_argument("该模式不支持多频结果");
    if (input.contains("ResultParts")) {
        const auto& parts = input.at("ResultParts");
        if (!parts.is_array())
            throw std::invalid_argument("ResultParts必须为结果名称数组");
        selection.parts.clear();
        for (const auto& part : parts)
            selection.parts.push_back(result::ReadKind(part.get<std::string>()));
    } else {
        selection.parts = result::DefaultParts(selection.mode, frequencyCount);
    }
    std::sort(selection.parts.begin(), selection.parts.end());
    if (selection.parts.empty())
        throw std::invalid_argument("ResultParts不能为空");
    auto previous = static_cast<ResultKind>(0);
    for (auto part : selection.parts) {
        if (part == previous || !result::SupportsResult(selection.mode, frequencyCount, part))
            throw std::invalid_argument("结果选择重复或不适用于当前模式");
        previous = part;
    }
    return selection;
}

std::string EncodeFastAcousticCbor(
    const bhc_interface& execution, const FastAcousticResultSelection& selection, const std::vector<double>& tl,
    const FastAcousticOutputOptions& options
)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto depth = static_cast<std::uint32_t>(params.Pos->Rz.size());
    const auto range = static_cast<std::uint32_t>(params.Pos->Rr.size());
    const auto sources = static_cast<std::uint32_t>(params.Pos->NSz);
    const auto frequencies = static_cast<std::uint32_t>(params.freqinfo->Nfreq);
    const std::array<const Eigen::VectorXd*, 6> axes{&params.Pos->Sz,           &params.Pos->Rz,
                                                     &params.Pos->Rr,           &params.Angles->alpha,
                                                     &params.freqinfo->freqvec, &params.freqinfo->weights};
    CborWriter writer(options);
    auto root = writer.Map(writer.root, 3);
    writer.Text(root, "format");
    writer.Text(root, "acoustic_cbor_v1");
    writer.Text(root, "runType");
    writer.Text(root, result::ModeName(selection.mode));
    writer.Text(root, "parts");
    auto parts = writer.Map(root, selection.parts.size());
    // 只合计连续数值载荷并留固定元数据余量；不精确计长，也不参与正文额度判定。
    std::size_t payload = 0;
    for (auto kind : selection.parts) {
        if (Availability(kind, execution) != ResultStatus::kAvailable)
            continue;
        if (kind == ResultKind::kTl)
            payload += tl.size() * sizeof(double);
        else if (kind == ResultKind::kSourceFields)
            payload += static_cast<std::size_t>(frequencies) * sources * depth * range * sizeof(std::complex<float>);
        else if (kind == ResultKind::kArrayField)
            payload += output.u_VerticalArray.size() * sizeof(std::complex<float>);
        else if (kind == ResultKind::kBroadbandIntensity)
            payload += output.broadbandIntensity.size() * sizeof(float);
        else if (kind == ResultKind::kCoordinates) {
            for (const auto* axis : axes)
                payload += axis->size() * sizeof(double);
        }
    }
    if (payload > 0)
        writer.ReserveAdditional(payload + 4096);
    for (auto kind : selection.parts) {
        Checkpoint(options);
        writer.Text(parts, result::KindName(kind));
        const auto status = Availability(kind, execution);
        std::size_t members = 3;
        if (status != ResultStatus::kAvailable)
            members = 1;
        else if (kind == ResultKind::kSourceFields || kind == ResultKind::kArrayField ||
                 kind == ResultKind::kArrivals || kind == ResultKind::kEigenRays)
            members = 4;
        else if (kind == ResultKind::kRays)
            members = 5;
        else if (kind == ResultKind::kCoordinates)
            members = 7;
        auto part = writer.Map(parts, members);
        writer.Text(part, "status");
        writer.Text(part, StatusName(status));
        if (status != ResultStatus::kAvailable) {
            writer.End(parts, part);
            continue;
        }
        switch (kind) {
            case ResultKind::kTl:
                Shape(writer, part, {depth, range});
                writer.Text(part, "values");
                writer.Typed(part, tl.data(), tl.size());
                break;
            case ResultKind::kSourceFields: {
                const auto count = static_cast<std::size_t>(sources) * depth * range;
                Shape(writer, part, {frequencies, sources, depth, range, 2});
                writer.Text(part, "phaseAvailable");
                writer.Boolean(
                    part, selection.mode == RunMode::kCoherent || selection.mode == RunMode::kCoherentReverb
                );
                writer.Text(part, "values");
                if (frequencies > 1)
                    writer.ComplexGroups(part, output.broadbandSourceFields);
                else
                    writer.Typed(part, reinterpret_cast<const float*>(output.u_AllSources), count * 2);
                break;
            }
            case ResultKind::kArrayField:
                Shape(writer, part, {depth, range, 2});
                writer.Text(part, "phaseAvailable");
                writer.Boolean(
                    part, frequencies == 1 &&
                              (selection.mode == RunMode::kCoherent || selection.mode == RunMode::kCoherentReverb)
                );
                writer.Text(part, "values");
                writer.Typed(
                    part, reinterpret_cast<const float*>(output.u_VerticalArray.data()),
                    output.u_VerticalArray.size() * 2
                );
                break;
            case ResultKind::kBroadbandIntensity:
                Shape(writer, part, {depth, range});
                writer.Text(part, "values");
                writer.Typed(part, output.broadbandIntensity.data(), output.broadbandIntensity.size());
                break;
            case ResultKind::kCoordinates: {
                constexpr std::array<std::string_view, 6> names{"sourceDepths", "receiverDepths", "receiverRanges",
                                                                "launchAngles", "frequencies",    "weights"};
                for (std::size_t i = 0; i < axes.size(); ++i) {
                    writer.Text(part, names[i]);
                    writer.Typed(part, axes[i]->data(), axes[i]->size());
                }
                break;
            }
            case ResultKind::kRays:
            case ResultKind::kEigenRays:
                Rays(writer, part, execution, kind);
                break;
            case ResultKind::kArrivals: {
                const auto& info = output.arrInfo;
                Shape(writer, part, {sources, depth, range});
                std::size_t count = 0;
                for (Eigen::Index i = 0; i < info.NArr.size(); ++i)
                    count += info.NArr(i);
                writer.Text(part, "blocks");
                Blocks<Arrival>(writer, part, count, params, [&](const auto& append) {
                    for (Eigen::Index i = 0; i < info.NArr.size(); ++i)
                        for (int j = 0; j < info.NArr(i); ++j)
                            append(info.Arr[static_cast<std::size_t>(i) * info.MaxNArr + j]);
                });
                Ends(writer, part, info.NArr.size(), [&](std::size_t i) { return info.NArr(i); });
                break;
            }
            case ResultKind::kEvents:
                Groups(writer, part, EventGroups(execution, selection.mode), params);
                break;
            case ResultKind::kCollisions:
                Groups(writer, part, output.allRayCollsions, params);
                break;
            case ResultKind::kArrayWeights: {
                std::size_t count = 0;
                for (std::uint32_t i = 0; i < frequencies; ++i)
                    count += Weights(execution, i).size();
                writer.Text(part, "blocks");
                Blocks<TxArrayElement>(writer, part, count, params, [&](const auto& append) {
                    for (std::uint32_t i = 0; i < frequencies; ++i)
                        for (const auto& value : Weights(execution, i))
                            append(value);
                });
                Ends(writer, part, frequencies, [&](std::size_t i) { return Weights(execution, i).size(); });
                break;
            }
        }
        writer.End(parts, part);
    }
    writer.End(root, parts);
    writer.End(writer.root, root);
    return writer.Finish();
}

std::string FastAcousticCbor(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticOutputOptions& options,
    FastAcousticRunStatistics& stats
)
{
    stats = {};
    if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
        (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop"))
        throw std::invalid_argument("此入口仅支持Bellhop");
    auto phaseStarted = std::chrono::steady_clock::now();
    const auto finishTiming = [&] {
        auto& elapsed = stats.encodingStarted ? stats.encodeMs : stats.solveMs;
        elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - phaseStarted).count();
    };
    try {
        bhc_interface execution(pool);
        execution.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        execution.from_json_value(input);
        auto& params = execution.getParams();
        // 现有结果接口只接入矩形场网格；这是输出能力边界，不重复原核物理规则。
        if (params.Beam->RunType != Run_Mode::MODE_R_Ray && params.Beam->GridType != Grid_Mode::MODE_R_Rectangular)
            throw std::invalid_argument("当前场及到达结果仅接入原核矩形网格");
        const auto selection = SelectResultParts(input, params.freqinfo->Nfreq);
        params.legacyRayCollisionOutput =
            std::find(selection.parts.begin(), selection.parts.end(), ResultKind::kCollisions) != selection.parts.end();
        Checkpoint(options);
        execution.run();
        stats.actualThreads = static_cast<std::uint32_t>(execution.GetWorkerCount());
        Checkpoint(options);
        std::vector<double> tl;
        if (std::find(selection.parts.begin(), selection.parts.end(), ResultKind::kTl) != selection.parts.end())
            tl = CalculateFastAcousticTl(execution);
        finishTiming();
        stats.encodingStarted = true;
        phaseStarted = std::chrono::steady_clock::now();
        auto bytes = EncodeFastAcousticCbor(execution, selection, tl, options);
        finishTiming();
        return bytes;
    } catch (...) {
        finishTiming();
        throw;
    }
}
