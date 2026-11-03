#include "AcousticExecutor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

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
using execution_contract::ExecutionCode;
using format::ResultKind;
using format::ResultStatus;
using format::RunMode;

class ExecutionStopped final : public std::exception
{
public:
    explicit ExecutionStopped(ExecutionCode code)
        : m_code(code)
    {
    }
    ExecutionCode Code() const noexcept { return m_code; }
    const char* what() const noexcept override { return "声学执行已停止"; }

private:
    ExecutionCode m_code;
};

void CheckStop(const AcousticExecutionOptions& options)
{
    if (std::chrono::steady_clock::now() >= options.deadline) {
        throw ExecutionStopped(ExecutionCode::kTimeout);
    }
    if (options.stopRequested && options.stopRequested()) {
        throw ExecutionStopped(ExecutionCode::kCancelled);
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
    if (params.freqinfo->Nfreq > 1) {
        return output.broadbandSourceFields.at(frequency);
    }
    const auto count = static_cast<std::size_t>(params.Pos->NSz) * params.Pos->Rz.size() * params.Pos->NRr;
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
        writer.Write<std::uint32_t>(params.Pos->NSz);
    writer.Write<std::uint32_t>(info.NRays);
    for (int i = 0; i < info.NRays; ++i) {
        if ((i % 4096) == 0)
            CheckStop(options);
        if (!std::isfinite(info.rayResult[i].SrcDeclAngle))
            throw std::runtime_error("实际发射角非有限");
        if (kind == ResultKind::kRays) {
            writer.WriteRecord(format::RayDescriptorRecord{
                i / params.Angles->Nalpha, i % params.Angles->Nalpha, info.rayResult[i].SrcDeclAngle
            });
        } else
            writer.Write<double>(info.rayResult[i].SrcDeclAngle);
    }
    std::uint64_t end = 0;
    for (int i = 0; i < info.NRays; ++i) {
        end += info.rayResult[i].Nsteps;
        writer.Write<std::uint32_t>(end);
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
    writer.Write<std::uint32_t>(groups.size());
    std::uint64_t end = 0;
    for (const auto& group : groups) {
        end += group.size();
        writer.Write<std::uint32_t>(end);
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
}  // namespace

std::string EncodeAcousticResult(
    const bhc_interface& execution, const format::RequestContext& context, const FastAcousticLocalResult* tl,
    const AcousticExecutionOptions& options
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
                writer.Write<std::uint32_t>(params.Pos->NSz);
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
                writer.Write<std::uint32_t>(params.Pos->NSz);
                std::uint64_t end = 0;
                for (Eigen::Index i = 0; i < info.NArr.size(); ++i) {
                    end += info.NArr(i);
                    writer.Write<std::uint32_t>(end);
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
                    writer.Write<std::uint32_t>(values.size());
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
                    writer.Write<std::uint32_t>(axes[i].size());
                for (auto axis : axes) {
                    for (double value : axis) {
                        if (!std::isfinite(value))
                            throw std::runtime_error("实际坐标含非有限数值");
                    }
                    writer.WriteValues<double>(axis);
                }
                break;
            }
        }
    }
    auto bytes = writer.Finish();
    CheckStop(options);
    return bytes;
}
AcousticExecutor::AcousticExecutor(std::size_t maxRunning)
{
    if (maxRunning == 0 || maxRunning > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("声学求解池容量必须为原核可表示的正整数");
    }
    m_pool = std::make_unique<ThreadPool>(maxRunning);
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
        const auto context = format::ReadRequestContext(input);
        if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
            (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
            throw std::invalid_argument("此入口仅支持 Bellhop");
        }
        const auto threads = std::min(options.allowedThreads, m_pool->Size());
        if (threads == 0) {
            result.outcome = plugin::ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "本次执行没有求解线程配额");
            return result;
        }
        input["NumThreads"] = threads;
        solving = std::chrono::steady_clock::now();
        bhc_interface execution(*m_pool);
        execution.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        execution.from_json_value(input);
        auto& params = execution.getParams();
        const bool ray = params.Beam->RunType == Run_Mode::MODE_R_Ray;
        if (!ray && params.Beam->GridType != Grid_Mode::MODE_R_Rectangular) {
            throw std::invalid_argument("当前场及到达结果仅接入原核矩形网格");
        }
        const auto& selected = context.parts;
        params.legacyRayCollisionOutput = std::ranges::find(selected, ResultKind::kCollisions) != selected.end();
        execution.setNumThreads(static_cast<int>(threads));
        CheckStop(options);
        execution.run();
        result.actualThreads = static_cast<std::uint32_t>(execution.getNumThreads());
        CheckStop(options);
        std::optional<FastAcousticLocalResult> tl;
        if (std::ranges::find(selected, ResultKind::kTl) != selected.end()) {
            tl = CalculateFastAcousticTl(execution);
        }
        finishTimings();
        encoding = std::chrono::steady_clock::now();
        result.outcome =
            plugin::ExecutorOutcome::Succeeded(EncodeAcousticResult(execution, context, tl ? &*tl : nullptr, options));
        finishTimings();
    } catch (const ExecutionStopped& error) {
        finishTimings();
        result.outcome = plugin::ExecutorOutcome::Failed(error.Code(), error.what());
    } catch (const nlohmann::json::exception& error) {
        finishTimings();
        result.outcome = plugin::ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, error.what());
    } catch (const std::invalid_argument& error) {
        const auto code = encoding ? ExecutionCode::kExecutionFailed : ExecutionCode::kInvalidArgument;
        finishTimings();
        result.outcome = plugin::ExecutorOutcome::Failed(code, error.what());
    } catch (const std::bad_alloc&) {
        finishTimings();
        result.outcome = plugin::ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "声学结果内存分配失败");
    } catch (const std::length_error& error) {
        finishTimings();
        result.outcome = plugin::ExecutorOutcome::Failed(ExecutionCode::kUnavailable, error.what());
    } catch (const std::exception& error) {
        finishTimings();
        result.outcome = plugin::ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, error.what());
    }
    return result;
}

bool AcousticExecutor::DrainUntil(std::chrono::steady_clock::time_point deadline)
{
    return m_pool->CloseAndDrainUntil(deadline);
}
}  // namespace dcp::fast_acoustic_plugin
