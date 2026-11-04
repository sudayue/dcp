#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "AcousticResultRequest.h"
#include "AcousticResultWriter.h"
#include "FastAcoustic.h"
#include "FastAcousticInternal.h"
#include "ThreadPool.h"
#include "bhc_interface.h"
#include "src/algorithm/boundry.h"

namespace {
namespace format = fast_acoustic_result;
using format::ResultKind;
using format::ResultStatus;
using format::RunMode;

void Checkpoint(const FastAcousticOutputOptions& options)
{
    if (options.checkpoint)
        options.checkpoint();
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

bool HasTlEvents(RunMode mode)
{
    return mode == RunMode::kCoherentReverb || mode == RunMode::kIncoherentReverb ||
           mode == RunMode::kSemiCoherentReverb;
}
std::uint64_t RayPointCount(const RayInfo& info)
{
    std::uint64_t count = 0;
    for (int i = 0; i < info.NRays; ++i) {
        count = Add(count, static_cast<std::uint64_t>(info.rayResult[i].Nsteps));
    }
    return count;
}

std::uint64_t ArrivalCount(const ArrInfo& info)
{
    std::uint64_t count = 0;
    for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
        count = Add(count, static_cast<std::uint64_t>(info.NArr(i)));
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

void BinaryRayPoint(format::ResultWriter& writer, const Ray2DPoint& point)
{
    writer.WriteValues<std::int32_t>(std::array<std::int32_t, 2>{point.NumTopBnc, point.NumBotBnc});
    writer.WriteValues<double>(std::array{
        point.x.x(), point.x.y(), point.t.x(), point.t.y(), point.p.x(), point.p.y(), point.q.x(), point.q.y(), point.c,
        point.Amp, point.Phase, point.tau.real(), point.tau.imag()
    });
}

void BinaryEvent(format::ResultWriter& writer, const ReverbRayEvent& event, const parameters& params)
{
    writer.WriteValues<std::int32_t>(std::array<std::int32_t, 8>{
        event.rayId, event.eventIndex, event.sourceIndex, params.hfmReverbOutput ? event.frequencyIndex : -1,
        event.numTopBncBefore, event.numBotBncBefore, event.numTopBncAfter, event.numBotBncAfter
    });
    writer.Write<std::uint8_t>(event.boundaryType);
    std::int32_t source = 0;
    switch (event.source) {
        case ReverbEventSource::MODE_NONE:
            source = 0;
            break;
        case ReverbEventSource::MODE_RAY:
            source = 1;
            break;
        case ReverbEventSource::MODE_TL:
            source = 2;
            break;
    }
    writer.Write(source);
    writer.WriteValues<double>(std::array{
        event.frequencyHz,      event.launchAngleDeg,  event.rangeM,        event.depthM,       event.travelTimeS,
        event.pathLengthM,      event.grazingAngleDeg, event.ampBefore,     event.ampAfter,     event.oneWayTLDb,
        event.reflectionLossDb, event.phaseBeforeRad,  event.phaseAfterRad, event.incidentDirR, event.incidentDirZ,
        event.normalR,          event.normalZ,         event.tangentR,      event.tangentZ,     event.cLocalMps
    });
    bool validMedium = false;
    if (event.boundaryType == 'S' || event.boundaryType == 'B') {
        const bool top = event.boundaryType == 'S';
        const auto condition = top ? params.Bdry->Top.HS.BC : params.Bdry->Bot.HS.BC;
        const bool medium = condition == BC_Mode::MODE_A_Half_space || condition == BC_Mode::MODE_G_Grain;
        validMedium = medium && (params.hfmReverbOutput || is_Long(top ? params.atiType : params.btyType));
    }
    writer.Write<std::uint8_t>(validMedium);
    const auto unavailable = std::numeric_limits<double>::quiet_NaN();
    writer.WriteValues<double>(std::array{
        validMedium ? event.boundaryCpMps : unavailable, validMedium ? event.boundaryCsMps : unavailable,
        validMedium ? event.boundaryRho : unavailable, event.rayPNorm, event.rayQNorm, event.rayP1, event.rayP2,
        event.rayQ1, event.rayQ2
    });
}

void BinaryArrival(format::ResultWriter& writer, const ::Arrival& value)
{
    writer.WriteValues<std::int32_t>(std::array<std::int32_t, 2>{value.NTopBnc, value.NBotBnc});
    writer.WriteValues<float>(std::array{
        value.SrcDeclAngle, value.SrcAzimAngle, value.RcvrDeclAngle, value.RcvrAzimAngle, value.A, value.Phase
    });
    writer.WriteValues<double>(std::array{value.delay.real(), value.delay.imag()});
}
void BinaryCollision(format::ResultWriter& writer, const RayCollison& value)
{
    writer.Write<std::int32_t>(value.NumBotBnc);
    writer.WriteValues<double>(std::array{value.x1, value.z1, value.x2, value.z2});
}
void BinaryArrayWeight(format::ResultWriter& writer, const TxArrayElement& value)
{
    writer.WriteValues<double>(std::array{
        value.depth, value.amplitude, value.phaseRad, value.soundSpeed, value.weight.real(), value.weight.imag()
    });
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
const std::vector<TxArrayElement>& Weights(const bhc_interface& execution, std::uint32_t frequency)
{
    const auto& output = execution.getOutput_const();
    if (execution.getParams_const().freqinfo->Nfreq > 1)
        return output.txArrayElementsByFrequency.at(frequency);
    return output.txArrayElements;
}
std::array<const Eigen::VectorXd*, 6> Coordinates(const parameters& params)
{
    return {&params.Pos->Sz,       &params.Pos->Rz,           &params.Pos->Rr,
            &params.Angles->alpha, &params.freqinfo->freqvec, &params.freqinfo->weights};
}
// 一次预留完整正文，避免大型组合结果反复扩容复制。
std::uint64_t BinarySize(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl
)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto cells = Multiply(context.depthCount, context.rangeCount);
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
                bytes = Multiply(tl->TLout.size(), sizeof(double));
                break;
            case ResultKind::kSourceFields:
                bytes = Add(8, Multiply(Multiply(cells, params.Pos->NSz), Multiply(context.frequencyCount, 8)));
                break;
            case ResultKind::kArrayField:
                bytes = Multiply(output.u_VerticalArray.size(), 8);
                break;
            case ResultKind::kRays:
            case ResultKind::kEigenRays: {
                const auto* info = kind == ResultKind::kRays ? &output.rayInfo : output.eigenInfo.eigenRayInfo;
                const auto points = RayPointCount(*info);
                const auto descriptor = kind == ResultKind::kRays ? format::kRayDescriptorBytes : sizeof(double);
                bytes =
                    Add(kind == ResultKind::kRays ? 8 : 4,
                        Add(Multiply(info->NRays, descriptor + 4), Multiply(points, format::kRayPointBytes)));
                break;
            }
            case ResultKind::kArrivals: {
                const auto& info = output.arrInfo;
                const auto groups = info.NArr.size();
                const auto count = ArrivalCount(info);
                bytes = Add(4, Add(Multiply(groups, 4), Multiply(count, format::kArrivalBytes)));
                break;
            }
            case ResultKind::kEvents: {
                const auto& groups = EventGroups(execution, context.mode);
                const auto count = GroupedCount(groups);
                bytes = Add(4, Add(Multiply(groups.size(), 4), Multiply(count, format::kEventBytes)));
                break;
            }
            case ResultKind::kBroadbandIntensity:
                bytes = Multiply(output.broadbandIntensity.size(), sizeof(float));
                break;
            case ResultKind::kArrayWeights:
                bytes = 4;
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f)
                    bytes = Add(bytes, Add(4, Multiply(Weights(execution, f).size(), format::kArrayWeightBytes)));
                break;
            case ResultKind::kCollisions: {
                const auto& groups = output.allRayCollsions;
                const auto count = GroupedCount(groups);
                bytes = Add(4, Add(Multiply(groups.size(), 4), Multiply(count, format::kCollisionBytes)));
                break;
            }
            case ResultKind::kCoordinates:
                bytes = 20;
                for (auto axis : Coordinates(params)) {
                    bytes = Add(bytes, Multiply(axis->size(), 8));
                }
                break;
        }
        total = Add(total, bytes);
    }
    return total;
}
void BinaryRays(
    format::ResultWriter& writer, const bhc_interface& execution, ResultKind kind,
    const FastAcousticOutputOptions& options
)
{
    const auto& params = execution.getParams_const();
    const auto& output = execution.getOutput_const();
    const auto& info = kind == ResultKind::kRays ? output.rayInfo : *output.eigenInfo.eigenRayInfo;
    if (kind == ResultKind::kRays)
        writer.Write<std::uint32_t>(params.Pos->NSz);
    writer.Write<std::uint32_t>(info.NRays);
    for (int i = 0; i < info.NRays; ++i) {
        if ((i % 4096) == 0)
            Checkpoint(options);
        if (!std::isfinite(info.rayResult[i].SrcDeclAngle))
            throw std::runtime_error("实际发射角非有限");
        if (kind == ResultKind::kRays) {
            writer.WriteValues<std::int32_t>(
                std::array<std::int32_t, 2>{i / params.Angles->Nalpha, i % params.Angles->Nalpha}
            );
        }
        writer.Write<double>(info.rayResult[i].SrcDeclAngle);
    }
    std::uint64_t end = 0;
    for (int i = 0; i < info.NRays; ++i) {
        end += info.rayResult[i].Nsteps;
        writer.Write<std::uint32_t>(end);
    }
    for (int i = 0; i < info.NRays; ++i) {
        Checkpoint(options);
        for (int point = 0; point < info.rayResult[i].Nsteps; ++point) {
            if ((point % 4096) == 0)
                Checkpoint(options);
            BinaryRayPoint(writer, info.rayResult[i].Ray[point]);
        }
    }
}
template <typename TRecord, typename TWriteRecord>
void BinaryGroups(
    format::ResultWriter& writer, const std::vector<std::vector<TRecord>>& groups,
    const FastAcousticOutputOptions& options, TWriteRecord writeRecord
)
{
    writer.Write<std::uint32_t>(groups.size());
    std::uint64_t end = 0;
    for (const auto& group : groups) {
        end += group.size();
        writer.Write<std::uint32_t>(end);
    }
    for (const auto& group : groups) {
        Checkpoint(options);
        for (std::size_t i = 0; i < group.size(); ++i) {
            if ((i % 4096) == 0)
                Checkpoint(options);
            writeRecord(group[i]);
        }
    }
}
void BinaryComplex(
    format::ResultWriter& writer, const std::complex<float>* values, std::size_t count,
    const FastAcousticOutputOptions& options
)
{
    constexpr std::size_t kChunkSize = 4096;
    for (std::size_t offset = 0; offset < count; offset += kChunkSize) {
        Checkpoint(options);
        writer.WriteComplexValues(values + offset, std::min(kChunkSize, count - offset));
    }
}
}  // namespace

std::string EncodeFastAcousticResult(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl,
    const FastAcousticOutputOptions& options
)
{
    const auto& params = execution.getParams_const();
    // SrcDepth 的原核读取尚未保证非空；实际声源数必须符合线上正数合同。
    if (params.Pos->NSz <= 0)
        throw std::runtime_error("原核实际声源数量必须为正数");
    format::ResultWriter writer(BinarySize(execution, context, tl), options.maxResultBytes);
    // 完整计长及256MiB额度已保证集合数量和累计终点可用u32表示，写出阶段不重复检查。
    const auto& output = execution.getOutput_const();
    for (auto kind : context.parts) {
        Checkpoint(options);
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
                writer.Write<std::uint32_t>(params.Pos->NSz);
                writer.Write(context.frequencyCount);
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f) {
                    if (params.freqinfo->Nfreq > 1) {
                        const auto& values = output.broadbandSourceFields.at(f);
                        BinaryComplex(writer, values.data(), values.size(), options);
                    } else {
                        const auto count =
                            static_cast<std::size_t>(params.Pos->NSz) * params.Pos->Rz.size() * params.Pos->NRr;
                        BinaryComplex(writer, output.u_AllSources, count, options);
                    }
                }
                break;
            case ResultKind::kArrayField:
                BinaryComplex(writer, output.u_VerticalArray.data(), output.u_VerticalArray.size(), options);
                break;
            case ResultKind::kRays:
            case ResultKind::kEigenRays:
                BinaryRays(writer, execution, kind, options);
                break;
            case ResultKind::kArrivals: {
                const auto& info = output.arrInfo;
                writer.Write<std::uint32_t>(params.Pos->NSz);
                std::uint64_t end = 0;
                for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
                    end += info.NArr(i);
                    writer.Write<std::uint32_t>(end);
                }
                for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
                    Checkpoint(options);
                    for (int j = 0; j < info.NArr(i); ++j) {
                        if ((j % 4096) == 0)
                            Checkpoint(options);
                        BinaryArrival(writer, info.Arr[static_cast<std::size_t>(i) * info.MaxNArr + j]);
                    }
                }
                break;
            }
            case ResultKind::kEvents:
                BinaryGroups(writer, EventGroups(execution, context.mode), options, [&](const ReverbRayEvent& event) {
                    BinaryEvent(writer, event, params);
                });
                break;
            case ResultKind::kBroadbandIntensity:
                writer.WriteValues<float>(output.broadbandIntensity);
                break;
            case ResultKind::kArrayWeights:
                writer.Write(context.frequencyCount);
                for (std::uint32_t f = 0; f < context.frequencyCount; ++f) {
                    const auto& values = Weights(execution, f);
                    writer.Write<std::uint32_t>(values.size());
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        if ((i % 4096) == 0)
                            Checkpoint(options);
                        BinaryArrayWeight(writer, values[i]);
                    }
                }
                break;
            case ResultKind::kCollisions:
                BinaryGroups(writer, output.allRayCollsions, options, [&](const RayCollison& collision) {
                    BinaryCollision(writer, collision);
                });
                break;
            case ResultKind::kCoordinates: {
                const auto axes = Coordinates(params);
                for (std::size_t i = 0; i < 5; ++i)
                    writer.Write<std::uint32_t>(axes[i]->size());
                for (const auto* axis : axes) {
                    for (Eigen::Index i = 0; i < axis->size(); ++i) {
                        if (!std::isfinite((*axis)[i]))
                            throw std::runtime_error("实际坐标含非有限数值");
                    }
                    writer.WriteValues<double>(axis->data(), static_cast<std::size_t>(axis->size()));
                }
                break;
            }
        }
    }
    auto bytes = writer.Finish();
    Checkpoint(options);
    return bytes;
}

std::string FastAcousticBinary(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticOutputOptions& options,
    FastAcousticRunStatistics& stats
)
{
    stats = {};
    const auto context = format::ReadRequestContext(input);
    if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
        (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
        throw std::invalid_argument("此入口仅支持 Bellhop");
    }
    auto phaseStarted = std::chrono::steady_clock::now();
    const auto finishTiming = [&] {
        auto& elapsedMs = stats.encodingStarted ? stats.encodeMs : stats.solveMs;
        elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - phaseStarted).count();
    };
    try {
        bhc_interface execution(pool);
        // 缺省模式先于解析建立，NumRays=0沿用原核自动估算。
        execution.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        execution.from_json_value(input);
        if (execution.getNumThreads() <= 0)
            throw std::invalid_argument("Bellhop 求解线程数必须为正");
        auto& params = execution.getParams();
        const bool ray = params.Beam->RunType == Run_Mode::MODE_R_Ray;
        if (!ray && params.Beam->GridType != Grid_Mode::MODE_R_Rectangular) {
            throw std::invalid_argument("当前场及到达结果仅接入原核矩形网格");
        }
        const auto& selected = context.parts;
        params.legacyRayCollisionOutput =
            std::find(selected.begin(), selected.end(), ResultKind::kCollisions) != selected.end();
        Checkpoint(options);
        execution.run();
        stats.actualThreads = static_cast<std::uint32_t>(execution.getNumThreads());
        Checkpoint(options);
        std::optional<FastAcousticLocalResult> tl;
        if (std::find(selected.begin(), selected.end(), ResultKind::kTl) != selected.end()) {
            tl = CalculateFastAcousticTl(execution);
        }
        finishTiming();
        stats.encodingStarted = true;
        phaseStarted = std::chrono::steady_clock::now();
        auto bytes = EncodeFastAcousticResult(execution, context, tl ? &*tl : nullptr, options);
        finishTiming();
        return bytes;
    } catch (...) {
        // 只补齐失败阶段耗时；包括checkpoint在内的原异常类型及内容继续传播。
        finishTiming();
        throw;
    }
}
