#include "AcousticExecutor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "AcousticJsonWriter.h"
#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "AcousticResultSerialization.h"
#include "FastAcousticInternal.h"
#include "ThreadPool.h"
#include "bhc_interface.h"
#include "src/algorithm/boundry.h"

namespace dcp::fast_acoustic_plugin {
namespace {
namespace format = fast_acoustic_result;
using format::ResultKind;
using format::ResultStatus;
using format::RunMode;

class ExecutionStopped final : public std::exception
{
public:
    explicit ExecutionStopped(AcousticExecutionCode code)
        : m_code(code)
    {
    }
    AcousticExecutionCode Code() const noexcept { return m_code; }
    const char* what() const noexcept override { return "声学执行已停止"; }

private:
    AcousticExecutionCode m_code;
};

void CheckStop(const AcousticExecutionOptions& options)
{
    if (std::chrono::steady_clock::now() >= options.deadline) {
        throw ExecutionStopped(AcousticExecutionCode::kTimeout);
    }
    if (options.stopRequested && options.stopRequested()) {
        throw ExecutionStopped(AcousticExecutionCode::kCancelled);
    }
}

std::uint64_t Add(std::uint64_t left, std::uint64_t right)
{
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        throw std::length_error("声学结果长度相加溢出");
    }
    return left + right;
}

std::uint64_t Multiply(std::uint64_t left, std::uint64_t right)
{
    if (right && left > std::numeric_limits<std::uint64_t>::max() / right) {
        throw std::length_error("声学结果长度相乘溢出");
    }
    return left * right;
}

std::uint32_t Count(std::size_t value)
{
    if (value > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("声学结果数量超过线上表示范围");
    }
    return static_cast<std::uint32_t>(value);
}

bool HasTlEvents(RunMode mode)
{
    return mode == RunMode::kCoherentReverb || mode == RunMode::kIncoherentReverb ||
           mode == RunMode::kSemiCoherentReverb;
}
std::uint64_t RayPointCount(const RayInfo& info)
{
    if (info.NRays < 0 || info.MaxPointsPerRay < 0 || (info.NRays && !info.rayResult)) {
        throw std::runtime_error("原核声线目录不合法");
    }
    std::uint64_t count = 0;
    for (int i = 0; i < info.NRays; ++i) {
        const auto& ray = info.rayResult[i];
        if (ray.Nsteps < 0 || ray.Nsteps > info.MaxPointsPerRay || (ray.Nsteps && !ray.Ray)) {
            throw std::runtime_error("原核声线有效点范围不合法");
        }
        count = Add(count, static_cast<std::uint64_t>(ray.Nsteps));
    }
    return count;
}

std::uint64_t ArrivalCount(const ArrInfo& info)
{
    if (info.MaxNArr < 0) {
        throw std::runtime_error("原核到达容量不合法");
    }
    std::uint64_t count = 0;
    for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
        const auto size = info.NArr(i);
        if (size < 0 || size > info.MaxNArr || (size && !info.Arr)) {
            throw std::runtime_error("原核到达有效记录范围不合法");
        }
        count = Add(count, static_cast<std::uint64_t>(size));
    }
    return count;
}

template <typename TRecord>
std::uint64_t GroupedCount(const std::vector<std::vector<TRecord>>& groups)
{
    std::uint64_t count = 0;
    for (const auto& group : groups) {
        count = Add(count, group.size());
    }
    return count;
}

const std::vector<std::vector<ReverbRayEvent>>& EventGroups(const bhc_interface& execution, RunMode mode)
{
    const auto& output = execution.getOutput_const();
    if (HasTlEvents(mode)) {
        return output.allReverbEventsFromTL;
    }
    return output.allReverbEventsFromRay;
}

format::RayPointRecord RayPoint(const Ray2DPoint& point)
{
    return {point.NumTopBnc, point.NumBotBnc, point.x.x(), point.x.y(),      point.t.x(),
            point.t.y(),     point.p.x(),     point.p.y(), point.q.x(),      point.q.y(),
            point.c,         point.Amp,       point.Phase, point.tau.real(), point.tau.imag()};
}

format::EventRecord Event(const ReverbRayEvent& event, const parameters& params)
{
    format::EventRecord record;
    record.rayId = event.rayId;
    record.eventIndex = event.eventIndex;
    record.sourceIndex = event.sourceIndex;
    record.frequencyIndex = params.hfmReverbOutput ? event.frequencyIndex : -1;
    record.numTopBncBefore = event.numTopBncBefore;
    record.numBotBncBefore = event.numBotBncBefore;
    record.numTopBncAfter = event.numTopBncAfter;
    record.numBotBncAfter = event.numBotBncAfter;
    record.boundaryType = static_cast<std::uint8_t>(event.boundaryType);
    switch (event.source) {
        case ReverbEventSource::MODE_NONE:
            record.source = 0;
            break;
        case ReverbEventSource::MODE_RAY:
            record.source = 1;
            break;
        case ReverbEventSource::MODE_TL:
            record.source = 2;
            break;
    }
    record.frequencyHz = event.frequencyHz;
    record.launchAngleDeg = event.launchAngleDeg;
    record.rangeM = event.rangeM;
    record.depthM = event.depthM;
    record.travelTimeS = event.travelTimeS;
    record.pathLengthM = event.pathLengthM;
    record.grazingAngleDeg = event.grazingAngleDeg;
    record.ampBefore = event.ampBefore;
    record.ampAfter = event.ampAfter;
    record.oneWayTLDb = event.oneWayTLDb;
    record.reflectionLossDb = event.reflectionLossDb;
    record.phaseBeforeRad = event.phaseBeforeRad;
    record.phaseAfterRad = event.phaseAfterRad;
    record.incidentDirR = event.incidentDirR;
    record.incidentDirZ = event.incidentDirZ;
    record.normalR = event.normalR;
    record.normalZ = event.normalZ;
    record.tangentR = event.tangentR;
    record.tangentZ = event.tangentZ;
    record.cLocalMps = event.cLocalMps;
    bool validMedium = false;
    if (event.boundaryType == 'S' || event.boundaryType == 'B') {
        const bool top = event.boundaryType == 'S';
        const auto condition = top ? params.Bdry->Top.HS.BC : params.Bdry->Bot.HS.BC;
        const bool medium = condition == BC_Mode::MODE_A_Half_space || condition == BC_Mode::MODE_G_Grain;
        validMedium = medium && (params.hfmReverbOutput || is_Long(top ? params.atiType : params.btyType));
    }
    record.boundaryMediumValid = validMedium;
    const auto unavailable = std::numeric_limits<double>::quiet_NaN();
    record.boundaryCpMps = validMedium ? event.boundaryCpMps : unavailable;
    record.boundaryCsMps = validMedium ? event.boundaryCsMps : unavailable;
    record.boundaryRho = validMedium ? event.boundaryRho : unavailable;
    record.rayPNorm = event.rayPNorm;
    record.rayQNorm = event.rayQNorm;
    record.rayP1 = event.rayP1;
    record.rayP2 = event.rayP2;
    record.rayQ1 = event.rayQ1;
    record.rayQ2 = event.rayQ2;
    return record;
}

template <typename TArrival>
format::ArrivalRecord Arrival(const TArrival& value)
{
    return {value.NTopBnc,       value.NBotBnc, value.SrcDeclAngle, value.SrcAzimAngle, value.RcvrDeclAngle,
            value.RcvrAzimAngle, value.A,       value.Phase,        value.delay.real(), value.delay.imag()};
}
template <typename TCollision>
format::CollisionRecord Collision(const TCollision& value)
{
    return {value.NumBotBnc, value.x1, value.z1, value.x2, value.z2};
}
format::ArrayWeightRecord ArrayWeight(const TxArrayElement& value)
{
    return {value.depth, value.amplitude, value.phaseRad, value.soundSpeed, value.weight.real(), value.weight.imag()};
}
ResultStatus Availability(ResultKind kind, const bhc_interface& execution, const format::RequestContext& context)
{
    const bool array = execution.getParams_const().txVerticalArray.enable;
    if (kind == ResultKind::kSourceFields && context.frequencyCount > 1 && !array)
        return ResultStatus::kNotRetained;
    if ((kind == ResultKind::kArrayField || kind == ResultKind::kArrayWeights) && !array)
        return ResultStatus::kNotComputed;
    return ResultStatus::kAvailable;
}
std::span<const std::complex<float>> SourceValues(const bhc_interface& execution, std::uint32_t frequency)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto count = Multiply(Multiply(params.Pos->NSz, params.Pos->Rz.size()), params.Pos->NRr);
    if (params.freqinfo->Nfreq > 1) {
        const auto& values = output.broadbandSourceFields.at(frequency);
        if (values.size() != count)
            throw std::runtime_error("原核逐频源场未完整留存");
        return values;
    }
    if (!output.u_AllSources)
        throw std::runtime_error("原核没有生成源场");
    return {output.u_AllSources, static_cast<std::size_t>(count)};
}
const std::vector<TxArrayElement>& Weights(const bhc_interface& execution, std::uint32_t frequency)
{
    const auto& output = execution.getOutput_const();
    if (execution.getParams_const().freqinfo->Nfreq > 1)
        return output.txArrayElementsByFrequency.at(frequency);
    return output.txArrayElements;
}
std::array<std::span<const double>, 6> Coordinates(const parameters& params)
{
    const auto axis = [](const auto& value) { return std::span<const double>(value.data(), value.size()); };
    return {axis(params.Pos->Sz),       axis(params.Pos->Rz),           axis(params.Pos->Rr),
            axis(params.Angles->alpha), axis(params.freqinfo->freqvec), axis(params.freqinfo->weights)};
}
std::uint64_t BinarySize(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl
)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto cells = Multiply(context.depthCount, context.rangeCount);
    if (params.Pos->Rz.size() != context.depthCount || params.Pos->NRr != static_cast<int>(context.rangeCount) ||
        params.freqinfo->Nfreq != static_cast<int>(context.frequencyCount) || params.Pos->NSz <= 0)
        throw std::runtime_error("原核实际网格或频率与请求profile不一致");
    std::uint64_t total = 0;
    for (auto kind : context.parts) {
        const bool optional =
            kind == ResultKind::kSourceFields || kind == ResultKind::kArrayField || kind == ResultKind::kArrayWeights;
        if (optional)
            total = Add(total, 1);
        if (Availability(kind, execution, context) != ResultStatus::kAvailable)
            continue;
        std::uint64_t bytes = 0;
        switch (kind) {
            case ResultKind::kTl:
                if (!tl || tl->TLout.size() != cells)
                    throw std::runtime_error("原核TL长度或有限值无效");
                bytes = Multiply(cells, sizeof(double));
                break;
            case ResultKind::kSourceFields:
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f)
                    static_cast<void>(SourceValues(execution, f));
                bytes = Add(8, Multiply(Multiply(cells, params.Pos->NSz), Multiply(context.frequencyCount, 8)));
                break;
            case ResultKind::kArrayField:
                if (output.u_VerticalArray.size() != cells)
                    throw std::runtime_error("原核阵场长度无效");
                bytes = Multiply(cells, 8);
                break;
            case ResultKind::kRays:
            case ResultKind::kEigenRays: {
                const auto* info = kind == ResultKind::kRays ? &output.rayInfo : output.eigenInfo.eigenRayInfo;
                if (!info)
                    throw std::runtime_error("原核声线结果缺失");
                const auto points = RayPointCount(*info);
                Count(points);
                for (int i = 0; i < info->NRays; ++i) {
                    if (!std::isfinite(info->rayResult[i].SrcDeclAngle))
                        throw std::runtime_error("实际发射角非有限");
                    if (kind == ResultKind::kRays &&
                        (params.Angles->Nalpha <= 0 || i / params.Angles->Nalpha >= params.Pos->NSz))
                        throw std::runtime_error("声线实际来源无效");
                }
                const auto descriptor = kind == ResultKind::kRays ? format::kRayDescriptorBytes : sizeof(double);
                bytes =
                    Add(kind == ResultKind::kRays ? 8 : 4,
                        Add(Multiply(info->NRays, descriptor + 4), Multiply(points, format::kRayPointBytes)));
                break;
            }
            case ResultKind::kArrivals: {
                const auto& info = output.arrInfo;
                const auto groups = Multiply(params.Pos->NSz, cells);
                if (groups != static_cast<std::uint64_t>(info.NArr.size()))
                    throw std::runtime_error("原核到达实际分组无效");
                const auto count = ArrivalCount(info);
                Count(count);
                bytes = Add(4, Add(Multiply(groups, 4), Multiply(count, format::kArrivalBytes)));
                break;
            }
            case ResultKind::kEvents: {
                const auto& groups = EventGroups(execution, context.mode);
                const auto count = GroupedCount(groups);
                Count(count);
                bytes = Add(4, Add(Multiply(groups.size(), 4), Multiply(count, format::kEventBytes)));
                break;
            }
            case ResultKind::kBroadbandIntensity:
                if (output.broadbandIntensity.size() != cells)
                    throw std::runtime_error("原核宽带声强长度无效");
                bytes = Multiply(cells, 4);
                break;
            case ResultKind::kArrayWeights:
                bytes = 4;
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f)
                    bytes = Add(bytes, Add(4, Multiply(Weights(execution, f).size(), format::kArrayWeightBytes)));
                break;
            case ResultKind::kCollisions: {
                const auto& groups = output.allRayCollsions;
                const auto count = GroupedCount(groups);
                Count(count);
                bytes = Add(4, Add(Multiply(groups.size(), 4), Multiply(count, format::kCollisionBytes)));
                break;
            }
            case ResultKind::kCoordinates:
                bytes = 20;
                for (auto axis : Coordinates(params)) {
                    bytes = Add(bytes, Multiply(axis.size(), 8));
                }
                break;
        }
        total = Add(total, bytes);
    }
    return total;
}
void BinaryRays(
    format::ResultWriter& writer, const bhc_interface& execution, ResultKind kind,
    const AcousticExecutionOptions& options
)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto& info = kind == ResultKind::kRays ? output.rayInfo : *output.eigenInfo.eigenRayInfo;
    if (kind == ResultKind::kRays)
        writer.Write(Count(params.Pos->NSz));
    writer.Write(Count(info.NRays));
    for (int i = 0; i < info.NRays; ++i) {
        if ((i % 4096) == 0)
            CheckStop(options);
        if (kind == ResultKind::kRays) {
            if (params.Angles->Nalpha <= 0)
                throw std::runtime_error("实际发射角数量无效");
            writer.WriteRecord(format::RayDescriptorRecord{
                i / params.Angles->Nalpha, i % params.Angles->Nalpha, info.rayResult[i].SrcDeclAngle
            });
        } else
            writer.Write<double>(info.rayResult[i].SrcDeclAngle);
    }
    std::uint64_t end = 0;
    for (int i = 0; i < info.NRays; ++i) {
        end = Add(end, info.rayResult[i].Nsteps);
        writer.Write(Count(end));
    }
    for (int i = 0; i < info.NRays; ++i) {
        CheckStop(options);
        for (int point = 0; point < info.rayResult[i].Nsteps; ++point) {
            if ((point % 4096) == 0)
                CheckStop(options);
            writer.WriteRecord(RayPoint(info.rayResult[i].Ray[point]));
        }
    }
}
template <typename TRecord>
void BinaryEnds(format::ResultWriter& writer, const std::vector<std::vector<TRecord>>& groups)
{
    writer.Write(Count(groups.size()));
    std::uint64_t end = 0;
    for (const auto& group : groups) {
        end = Add(end, group.size());
        writer.Write(Count(end));
    }
}
void BinaryComplex(
    format::ResultWriter& writer, std::span<const std::complex<float>> values, const AcousticExecutionOptions& options
)
{
    constexpr std::size_t kChunkSize = 4096;
    for (std::size_t offset = 0; offset < values.size(); offset += kChunkSize) {
        CheckStop(options);
        writer.WriteComplexValues(values.subspan(offset, std::min(kChunkSize, values.size() - offset)));
    }
}
std::string EncodeBinary(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl,
    const AcousticExecutionOptions& options
)
{
    const auto total = BinarySize(execution, context, tl);
    format::ResultWriter writer(total, options.maxResultBytes);
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    for (auto kind : context.parts) {
        CheckStop(options);
        const auto status = Availability(kind, execution, context);
        if (kind == ResultKind::kSourceFields || kind == ResultKind::kArrayField || kind == ResultKind::kArrayWeights)
            writer.Write(static_cast<std::uint8_t>(status));
        if (status != ResultStatus::kAvailable)
            continue;
        switch (kind) {
            case ResultKind::kTl:
                writer.WriteValues<double>(tl->TLout);
                break;
            case ResultKind::kSourceFields:
                writer.Write(Count(params.Pos->NSz));
                writer.Write(context.frequencyCount);
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f)
                    BinaryComplex(writer, SourceValues(execution, f), options);
                break;
            case ResultKind::kArrayField:
                BinaryComplex(writer, output.u_VerticalArray, options);
                break;
            case ResultKind::kRays:
            case ResultKind::kEigenRays:
                BinaryRays(writer, execution, kind, options);
                break;
            case ResultKind::kArrivals: {
                const auto& info = output.arrInfo;
                writer.Write(Count(params.Pos->NSz));
                std::uint64_t end = 0;
                for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
                    end = Add(end, info.NArr(i));
                    writer.Write(Count(end));
                }
                for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
                    CheckStop(options);
                    for (int j = 0; j < info.NArr(i); ++j) {
                        if ((j % 4096) == 0)
                            CheckStop(options);
                        writer.WriteRecord(Arrival(info.Arr[static_cast<std::size_t>(i) * info.MaxNArr + j]));
                    }
                }
                break;
            }
            case ResultKind::kEvents:
                BinaryEnds(writer, EventGroups(execution, context.mode));
                for (const auto& group : EventGroups(execution, context.mode)) {
                    CheckStop(options);
                    for (std::size_t i = 0; i < group.size(); ++i) {
                        if ((i % 4096) == 0)
                            CheckStop(options);
                        writer.WriteRecord(Event(group[i], params));
                    }
                }
                break;
            case ResultKind::kBroadbandIntensity:
                writer.WriteValues<float>(output.broadbandIntensity);
                break;
            case ResultKind::kArrayWeights:
                writer.Write(context.frequencyCount);
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f) {
                    const auto& values = Weights(execution, f);
                    writer.Write(Count(values.size()));
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        if ((i % 4096) == 0)
                            CheckStop(options);
                        writer.WriteRecord(ArrayWeight(values[i]));
                    }
                }
                break;
            case ResultKind::kCollisions:
                BinaryEnds(writer, output.allRayCollsions);
                for (const auto& group : output.allRayCollsions) {
                    CheckStop(options);
                    for (std::size_t i = 0; i < group.size(); ++i) {
                        if ((i % 4096) == 0)
                            CheckStop(options);
                        writer.WriteRecord(Collision(group[i]));
                    }
                }
                break;
            case ResultKind::kCoordinates: {
                const auto axes = Coordinates(params);
                for (std::size_t i = 0; i < 5; ++i)
                    writer.Write(Count(axes[i].size()));
                for (auto axis : axes)
                    writer.WriteValues<double>(axis);
                break;
            }
        }
    }
    auto bytes = writer.Finish();
    CheckStop(options);
    static_cast<void>(format::Decode(bytes, context));
    CheckStop(options);
    return bytes;
}
void JsonGrid(AcousticJsonWriter& writer, const format::RequestContext& context)
{
    writer.Key("NRz");
    writer.Number(context.depthCount);
    writer.Key("NRr");
    writer.Number(context.rangeCount);
}
void JsonComplex(AcousticJsonWriter& writer, std::span<const std::complex<float>> values)
{
    writer.Array();
    for (auto value : values) {
        writer.Array();
        writer.Number(value.real());
        writer.Number(value.imag());
        writer.End();
    }
    writer.End();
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
    throw std::logic_error("未知可用性");
}
void JsonRays(AcousticJsonWriter& writer, const bhc_interface& execution, ResultKind kind)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto& info = kind == ResultKind::kRays ? output.rayInfo : *output.eigenInfo.eigenRayInfo;
    if (kind == ResultKind::kEigenRays) {
        writer.Object();
        writer.Key("association");
        writer.String("not_retained");
        writer.Key("rays");
    }
    writer.Array();
    for (int i = 0; i < info.NRays; ++i) {
        writer.Object();
        if (kind == ResultKind::kRays) {
            if (params.Angles->Nalpha <= 0 || i / params.Angles->Nalpha >= params.Pos->NSz)
                throw std::runtime_error("声线实际来源无效");
            writer.Key("sourceIndex");
            writer.Number(i / params.Angles->Nalpha);
            writer.Key("angleIndex");
            writer.Number(i % params.Angles->Nalpha);
        }
        writer.Key("launchAngleDeg");
        writer.Number(info.rayResult[i].SrcDeclAngle);
        writer.Key("points");
        writer.Array();
        for (int point = 0; point < info.rayResult[i].Nsteps; ++point)
            writer.Record(RayPoint(info.rayResult[i].Ray[point]));
        writer.End();
        writer.End();
    }
    writer.End();
    if (kind == ResultKind::kEigenRays)
        writer.End();
}
std::string EncodeJson(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl,
    const AcousticExecutionOptions& options
)
{
    // 复用同一有效记录/维度检查；JSON仅按实际UTF-8字节计费，不套用binary长度额度。
    static_cast<void>(BinarySize(execution, context, tl));
    AcousticJsonWriter writer(options.maxResultBytes, [&] { CheckStop(options); });
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto cells = static_cast<std::size_t>(context.depthCount) * context.rangeCount;
    const bool coherent = context.mode == RunMode::kCoherent || context.mode == RunMode::kCoherentReverb;
    writer.Object();
    writer.Key("RunType");
    writer.String(format::ModeName(context.mode));
    for (auto kind : context.parts) {
        CheckStop(options);
        writer.Key(format::KindName(kind));
        const auto status = Availability(kind, execution, context);
        const bool optional =
            kind == ResultKind::kSourceFields || kind == ResultKind::kArrayField || kind == ResultKind::kArrayWeights;
        if (optional) {
            writer.Object();
            writer.Key("status");
            writer.String(StatusName(status));
            if (status != ResultStatus::kAvailable) {
                writer.End();
                continue;
            }
        }
        switch (kind) {
            case ResultKind::kTl:
                writer.Object();
                JsonGrid(writer, context);
                writer.Key("selection");
                writer.String(params.txVerticalArray.enable ? "array_sum" : "first_source");
                writer.Key("TLout");
                writer.Array();
                for (double value : tl->TLout) {
                    if (!std::isfinite(value))
                        throw std::runtime_error("原核TL含非有限数值");
                    writer.Number(value);
                }
                writer.End();
                writer.End();
                break;
            case ResultKind::kSourceFields:
                JsonGrid(writer, context);
                writer.Key("has_phase");
                writer.Boolean(coherent);
                writer.Key("values");
                writer.Array();
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f) {
                    writer.Array();
                    const auto values = SourceValues(execution, f);
                    for (int s = 0; s < params.Pos->NSz; ++s)
                        JsonComplex(writer, values.subspan(s * cells, cells));
                    writer.End();
                }
                writer.End();
                writer.End();
                break;
            case ResultKind::kArrayField:
                JsonGrid(writer, context);
                writer.Key("has_phase");
                writer.Boolean(coherent && context.frequencyCount == 1);
                writer.Key("values");
                JsonComplex(writer, output.u_VerticalArray);
                writer.End();
                break;
            case ResultKind::kRays:
            case ResultKind::kEigenRays:
                JsonRays(writer, execution, kind);
                break;
            case ResultKind::kArrivals: {
                writer.Object();
                writer.Key("truncation");
                writer.String("unknown");
                writer.Key("values");
                writer.Array();
                const auto& info = output.arrInfo;
                std::size_t group = 0;
                for (int s = 0; s < params.Pos->NSz; ++s) {
                    writer.Array();
                    for (std::uint32_t d = 0; d < context.depthCount; ++d) {
                        writer.Array();
                        for (std::uint32_t range = 0; range < context.rangeCount; ++range, ++group) {
                            writer.Array();
                            for (int j = 0; j < info.NArr(group); ++j)
                                writer.Record(Arrival(info.Arr[group * info.MaxNArr + j]));
                            writer.End();
                        }
                        writer.End();
                    }
                    writer.End();
                }
                writer.End();
                writer.End();
                break;
            }
            case ResultKind::kEvents:
                writer.Object();
                writer.Key("volume_loss");
                writer.String("not_computed");
                writer.Key("groups");
                writer.Array();
                for (const auto& group : EventGroups(execution, context.mode)) {
                    writer.Array();
                    for (const auto& event : group)
                        writer.Record(Event(event, params));
                    writer.End();
                }
                writer.End();
                writer.End();
                break;
            case ResultKind::kBroadbandIntensity:
                writer.Object();
                JsonGrid(writer, context);
                writer.Key("values");
                writer.Array();
                for (float value : output.broadbandIntensity)
                    writer.Number(value);
                writer.End();
                writer.End();
                break;
            case ResultKind::kArrayWeights:
                writer.Key("values");
                writer.Array();
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f) {
                    writer.Array();
                    for (const auto& value : Weights(execution, f))
                        writer.Record(ArrayWeight(value));
                    writer.End();
                }
                writer.End();
                writer.End();
                break;
            case ResultKind::kCollisions:
                writer.Object();
                writer.Key("groups");
                writer.Array();
                for (const auto& group : output.allRayCollsions) {
                    writer.Array();
                    for (const auto& value : group)
                        writer.Record(Collision(value));
                    writer.End();
                }
                writer.End();
                writer.End();
                break;
            case ResultKind::kCoordinates: {
                writer.Object();
                constexpr std::array<std::string_view, 6> kNames{"sourceDepths", "receiverDepths", "receiverRanges",
                                                                 "launchAngles", "frequencies",    "weights"};
                const auto axes = Coordinates(params);
                for (std::size_t i = 0; i < axes.size(); ++i) {
                    writer.Key(kNames[i]);
                    writer.Array();
                    for (double value : axes[i]) {
                        if (!std::isfinite(value))
                            throw std::runtime_error("实际坐标含非有限数值");
                        writer.Number(value);
                    }
                    writer.End();
                }
                writer.End();
                break;
            }
        }
    }
    writer.End();
    return writer.Finish();
}
}  // namespace

std::string EncodeAcousticResult(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl,
    const AcousticExecutionOptions& options
)
{
    if (options.outputEncoding == AcousticResultEncoding::kBinary)
        return EncodeBinary(execution, context, tl, options);
    if (options.outputEncoding == AcousticResultEncoding::kJson)
        return EncodeJson(execution, context, tl, options);
    throw std::invalid_argument("声学结果表示未知");
}

struct AcousticExecutor::Impl
{
    explicit Impl(std::size_t maxRunning)
        : pool(maxRunning)
    {
    }
    ThreadPool pool;
};

AcousticExecutor::AcousticExecutor(std::size_t maxRunning)
{
    if (maxRunning == 0 || maxRunning > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("声学求解池容量必须为原核可表示的正整数");
    }
    m_impl = std::make_unique<Impl>(maxRunning);
}

AcousticExecutor::~AcousticExecutor() = default;

AcousticExecutionResult AcousticExecutor::Execute(nlohmann::json input, const AcousticExecutionOptions& options)
{
    AcousticExecutionResult result;
    std::optional<std::chrono::steady_clock::time_point> solving;
    std::optional<std::chrono::steady_clock::time_point> encoding;
    const auto finishTimings = [&] {
        const auto now = std::chrono::steady_clock::now();
        if (solving) {
            result.solveMs = std::chrono::duration<double, std::milli>(now - *solving).count();
            solving.reset();
        }
        if (encoding) {
            result.encodeMs = std::chrono::duration<double, std::milli>(now - *encoding).count();
            encoding.reset();
        }
    };
    try {
        CheckStop(options);
        if (!input.is_object()) {
            throw std::invalid_argument("物理 JSON 根节点必须为对象");
        }
        if (input.contains("ResultFormat")) {
            throw std::invalid_argument("ResultFormat已移除，请使用HTTP Accept");
        }
        if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
            (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
            throw std::invalid_argument("此入口仅支持 Bellhop");
        }
        const auto threads = std::min(options.allowedThreads, m_impl->pool.Size());
        if (threads == 0) {
            result.value = AcousticExecutionFailure{AcousticExecutionCode::kUnavailable, "本次执行没有求解线程配额"};
            return result;
        }
        const auto context = format::ReadRequestContext(input);
        input["NumThreads"] = threads;
        solving = std::chrono::steady_clock::now();
        bhc_interface execution(m_impl->pool);
        execution.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        execution.from_json_value(input);
        auto& params = execution.getParams();
        const bool ray = params.Beam->RunType == Run_Mode::MODE_R_Ray;
        if (!ray && params.Beam->GridType != Grid_Mode::MODE_R_Rectangular) {
            throw std::invalid_argument("当前场及到达结果仅接入原核矩形网格");
        }
        const bool broadband = params.freqinfo->Nfreq > 1;
        const auto& selected = context.parts;
        params.legacyRayCollisionOutput = std::ranges::find(selected, ResultKind::kCollisions) != selected.end();
        execution.setNumThreads(static_cast<int>(threads));
        CheckStop(options);
        execution.run();
        result.actualThreads = Count(execution.getNumThreads());
        CheckStop(options);
        std::optional<FastAcousticLocalResult> tl;
        if (std::ranges::find(selected, ResultKind::kTl) != selected.end() && !broadband) {
            tl = CalculateFastAcousticTl(execution);
        }
        finishTimings();
        encoding = std::chrono::steady_clock::now();
        result.value = EncodeAcousticResult(execution, context, tl ? &*tl : nullptr, options);
        finishTimings();
    } catch (const ExecutionStopped& error) {
        finishTimings();
        result.value = AcousticExecutionFailure{error.Code(), error.what()};
    } catch (const nlohmann::json::exception& error) {
        finishTimings();
        result.value = AcousticExecutionFailure{AcousticExecutionCode::kInvalidArgument, error.what()};
    } catch (const std::invalid_argument& error) {
        const auto code = encoding ? AcousticExecutionCode::kExecutionFailed : AcousticExecutionCode::kInvalidArgument;
        finishTimings();
        result.value = AcousticExecutionFailure{code, error.what()};
    } catch (const std::bad_alloc&) {
        finishTimings();
        result.value = AcousticExecutionFailure{AcousticExecutionCode::kUnavailable, "声学结果内存分配失败"};
    } catch (const std::length_error& error) {
        finishTimings();
        result.value = AcousticExecutionFailure{AcousticExecutionCode::kUnavailable, error.what()};
    } catch (const std::exception& error) {
        finishTimings();
        result.value = AcousticExecutionFailure{AcousticExecutionCode::kExecutionFailed, error.what()};
    }
    return result;
}

bool AcousticExecutor::DrainUntil(std::chrono::steady_clock::time_point deadline)
{
    return m_impl->pool.CloseAndDrainUntil(deadline);
}
}  // namespace dcp::fast_acoustic_plugin
