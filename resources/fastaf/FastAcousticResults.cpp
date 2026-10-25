#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "FastAcousticInternal.h"
#include "bhc_interface.h"
#include "boundry.h"

namespace {
template <typename T, typename F>
std::vector<T> Collect(std::size_t count, F read)
{
    std::vector<T> values;
    values.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
        values.push_back(static_cast<T>(read(i)));
    return values;
}

template <typename T>
void Add(
    FastAcousticResultBlock& block, std::string name, std::vector<std::uint64_t> shape, std::vector<T> values,
    std::string unit = "native"
)
{
    std::uint64_t count = 1;
    for (const auto dimension : shape) {
        if (dimension && count > std::numeric_limits<std::uint64_t>::max() / dimension)
            throw std::length_error("结果维度乘积溢出");
        count *= dimension;
    }
    if (count != values.size())
        throw std::runtime_error("结果列长度与维度不一致");
    block.metadata["units"][name] = std::move(unit);
    block.columns.push_back({std::move(name), std::move(shape), std::move(values)});
}

template <typename TVector>
std::vector<double> CopyVector(const TVector& values)
{
    return Collect<double>(static_cast<std::size_t>(values.size()), [&](auto i) { return values(i); });
}

FastAcousticResultBlock Rays(const RayInfo& info, bool eigen, int angleCount)
{
    FastAcousticResultBlock block{FastAcousticBlockType::kRays};
    block.metadata["role"] = eigen ? "eigen_rays" : "rays";
    block.metadata["association"] = eigen ? "not_retained" : "source_then_launch_angle";
    block.metadata["max_points_per_ray"] = info.MaxPointsPerRay;
    std::vector<std::uint64_t> offsets{0};
    std::vector<double> angles;
    std::vector<const Ray2DPoint*> points;
    const auto rays = static_cast<std::size_t>(info.NRays);
    for (std::size_t i = 0; i < rays; ++i) {
        const auto& ray = info.rayResult[i];
        if (ray.Nsteps < 0 || ray.Nsteps > info.MaxPointsPerRay || (ray.Nsteps && !ray.Ray))
            throw std::runtime_error("原核声线有效点范围不合法");
        angles.push_back(ray.SrcDeclAngle);
        for (int p = 0; p < ray.Nsteps; ++p)
            points.push_back(ray.Ray + p);
        offsets.push_back(points.size());
    }
    Add(block, "offsets", {rays + 1}, std::move(offsets), "index");
    Add(block, "SrcDeclAngle", {rays}, std::move(angles), "deg");
    if (!eigen) {
        Add(block, "sourceIndex", {rays}, Collect<std::int32_t>(rays, [&](auto i) { return i / angleCount; }), "index");
        Add(block, "angleIndex", {rays}, Collect<std::int32_t>(rays, [&](auto i) { return i % angleCount; }), "index");
    }
    const auto n = points.size();
    Add(block, "NumTopBnc", {n}, Collect<std::int32_t>(n, [&](auto i) { return points[i]->NumTopBnc; }), "count");
    Add(block, "NumBotBnc", {n}, Collect<std::int32_t>(n, [&](auto i) { return points[i]->NumBotBnc; }), "count");
    Add(block, "x", {n, 2}, Collect<double>(n * 2, [&](auto i) { return points[i / 2]->x(i % 2); }), "m");
    Add(block, "t", {n, 2}, Collect<double>(n * 2, [&](auto i) { return points[i / 2]->t(i % 2); }), "s/m");
    Add(block, "p", {n, 2}, Collect<double>(n * 2, [&](auto i) { return points[i / 2]->p(i % 2); }));
    Add(block, "q", {n, 2}, Collect<double>(n * 2, [&](auto i) { return points[i / 2]->q(i % 2); }));
    Add(block, "c", {n}, Collect<double>(n, [&](auto i) { return points[i]->c; }), "m/s");
    Add(block, "Amp", {n}, Collect<double>(n, [&](auto i) { return points[i]->Amp; }));
    Add(block, "Phase", {n}, Collect<double>(n, [&](auto i) { return points[i]->Phase; }), "rad");
    Add(block, "tau", {n, 2},
        Collect<double>(n * 2, [&](auto i) { return i % 2 ? points[i / 2]->tau.imag() : points[i / 2]->tau.real(); }),
        "s");
    return block;
}

FastAcousticResultBlock Arrivals(const ArrInfo& info)
{
    FastAcousticResultBlock block{FastAcousticBlockType::kArrivals};
    block.metadata["max_arrivals_per_cell"] = info.MaxNArr;
    block.metadata["truncation_status"] = "unknown";
    block.metadata["order"] = "native_postprocess_order";
    block.metadata["azimuth"] = "undefined_in_2d_nan";
    std::vector<std::uint64_t> offsets{0};
    std::vector<const Arrival*> rows;
    const auto cells = static_cast<std::size_t>(info.NArr.size());
    for (std::size_t i = 0; i < cells; ++i) {
        const auto count = info.NArr(i);
        if (count < 0 || count > info.MaxNArr || (count && !info.Arr))
            throw std::runtime_error("原核到达有效记录范围不合法");
        for (int j = 0; j < count; ++j)
            rows.push_back(info.Arr + i * info.MaxNArr + j);
        offsets.push_back(rows.size());
    }
    Add(block, "offsets", {cells + 1}, std::move(offsets), "index");
    Add(block, "MaxNPerSource", {static_cast<std::uint64_t>(info.MaxNPerSource.size())},
        Collect<std::int32_t>(info.MaxNPerSource.size(), [&](auto i) { return info.MaxNPerSource(i); }), "count");
    const auto n = rows.size();
    Add(block, "NTopBnc", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->NTopBnc; }), "count");
    Add(block, "NBotBnc", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->NBotBnc; }), "count");
    Add(block, "SrcDeclAngle", {n}, Collect<float>(n, [&](auto i) { return rows[i]->SrcDeclAngle; }), "deg");
    Add(block, "SrcAzimAngle", {n}, Collect<float>(n, [&](auto i) { return rows[i]->SrcAzimAngle; }), "deg");
    Add(block, "RcvrDeclAngle", {n}, Collect<float>(n, [&](auto i) { return rows[i]->RcvrDeclAngle; }), "deg");
    Add(block, "RcvrAzimAngle", {n}, Collect<float>(n, [&](auto i) { return rows[i]->RcvrAzimAngle; }), "deg");
    Add(block, "A", {n}, Collect<float>(n, [&](auto i) { return rows[i]->A; }), "native");
    Add(block, "Phase", {n}, Collect<float>(n, [&](auto i) { return rows[i]->Phase; }), "rad");
    Add(block, "delay", {n, 2},
        Collect<double>(n * 2, [&](auto i) { return i % 2 ? rows[i / 2]->delay.imag() : rows[i / 2]->delay.real(); }),
        "s");
    return block;
}

FastAcousticResultBlock Events(
    const std::vector<std::vector<ReverbRayEvent>>& groups, const char* role, const parameters& params
)
{
    FastAcousticResultBlock block{FastAcousticBlockType::kEvents};
    block.metadata["role"] = role;
    block.metadata["order"] = "native_append_order_not_global_time";
    block.metadata["pathLengthM"] = "native_estimate_time_times_local_speed";
    block.metadata["reflectionLossDb"] = "20log10_amp_after_over_before";
    block.metadata["volume_loss_fields"] = "not_computed_default_values";
    std::vector<std::uint64_t> offsets{0};
    std::vector<const ReverbRayEvent*> rows;
    for (const auto& group : groups) {
        for (const auto& row : group)
            rows.push_back(&row);
        offsets.push_back(rows.size());
    }
    Add(block, "offsets", {groups.size() + 1}, std::move(offsets), "index");
    const auto n = rows.size();
    Add(block, "rayId", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->rayId; }), "index_or_count");
    Add(block, "eventIndex", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->eventIndex; }),
        "index_or_count");
    Add(block, "sourceIndex", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->sourceIndex; }),
        "index_or_count");
    if (params.hfmReverbOutput) {
        Add(block, "frequencyIndex", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->frequencyIndex; }),
            "index_or_count");
    } else {
        block.metadata["frequencyIndex"] = "not_initialized_in_original";
    }
    Add(block, "numTopBncBefore", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->numTopBncBefore; }),
        "index_or_count");
    Add(block, "numBotBncBefore", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->numBotBncBefore; }),
        "index_or_count");
    Add(block, "numTopBncAfter", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->numTopBncAfter; }),
        "index_or_count");
    Add(block, "numBotBncAfter", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->numBotBncAfter; }),
        "index_or_count");
    Add(block, "boundaryType", {n}, Collect<std::uint8_t>(n, [&](auto i) { return rows[i]->boundaryType; }), "ascii");
    Add(block, "source", {n}, Collect<std::int32_t>(n, [&](auto i) { return static_cast<int>(rows[i]->source); }),
        "none_0_ray_1_tl_2");
    Add(block, "frequencyHz", {n}, Collect<double>(n, [&](auto i) { return rows[i]->frequencyHz; }), "Hz");
    Add(block, "launchAngleDeg", {n}, Collect<double>(n, [&](auto i) { return rows[i]->launchAngleDeg; }), "deg");
    Add(block, "rangeM", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rangeM; }), "m");
    Add(block, "depthM", {n}, Collect<double>(n, [&](auto i) { return rows[i]->depthM; }), "m");
    Add(block, "travelTimeS", {n}, Collect<double>(n, [&](auto i) { return rows[i]->travelTimeS; }), "s");
    Add(block, "pathLengthM", {n}, Collect<double>(n, [&](auto i) { return rows[i]->pathLengthM; }), "m");
    Add(block, "grazingAngleDeg", {n}, Collect<double>(n, [&](auto i) { return rows[i]->grazingAngleDeg; }), "deg");
    Add(block, "ampBefore", {n}, Collect<double>(n, [&](auto i) { return rows[i]->ampBefore; }), "native");
    Add(block, "ampAfter", {n}, Collect<double>(n, [&](auto i) { return rows[i]->ampAfter; }), "native");
    Add(block, "oneWayTLDb", {n}, Collect<double>(n, [&](auto i) { return rows[i]->oneWayTLDb; }), "dB");
    Add(block, "reflectionLossDb", {n}, Collect<double>(n, [&](auto i) { return rows[i]->reflectionLossDb; }), "dB");
    Add(block, "phaseBeforeRad", {n}, Collect<double>(n, [&](auto i) { return rows[i]->phaseBeforeRad; }), "rad");
    Add(block, "phaseAfterRad", {n}, Collect<double>(n, [&](auto i) { return rows[i]->phaseAfterRad; }), "rad");
    Add(block, "incidentDirR", {n}, Collect<double>(n, [&](auto i) { return rows[i]->incidentDirR; }), "1");
    Add(block, "incidentDirZ", {n}, Collect<double>(n, [&](auto i) { return rows[i]->incidentDirZ; }), "1");
    Add(block, "normalR", {n}, Collect<double>(n, [&](auto i) { return rows[i]->normalR; }), "1");
    Add(block, "normalZ", {n}, Collect<double>(n, [&](auto i) { return rows[i]->normalZ; }), "1");
    Add(block, "tangentR", {n}, Collect<double>(n, [&](auto i) { return rows[i]->tangentR; }), "1");
    Add(block, "tangentZ", {n}, Collect<double>(n, [&](auto i) { return rows[i]->tangentZ; }), "1");
    Add(block, "cLocalMps", {n}, Collect<double>(n, [&](auto i) { return rows[i]->cLocalMps; }), "m/s");
    // 原短格式只初始化几何；普通事件的介质列可能来自未初始化HS，不能作为有效结果读取。
    const auto validMedium = [&](std::size_t i) {
        const auto boundary = rows[i]->boundaryType;
        if (boundary != 'S' && boundary != 'B')
            return false;
        const bool top = boundary == 'S';
        const auto condition = top ? params.Bdry->Top.HS.BC : params.Bdry->Bot.HS.BC;
        const bool medium = condition == BC_Mode::MODE_A_Half_space || condition == BC_Mode::MODE_G_Grain;
        return medium && (params.hfmReverbOutput || is_Long(top ? params.atiType : params.btyType));
    };
    const auto unavailable = std::numeric_limits<double>::quiet_NaN();
    block.metadata["boundaryMediumValid"] = "1=initialized_medium;0=unavailable_nan";
    Add(block, "boundaryMediumValid", {n}, Collect<std::uint8_t>(n, validMedium), "bool");
    Add(block, "boundaryCpMps", {n},
        Collect<double>(n, [&](auto i) { return validMedium(i) ? rows[i]->boundaryCpMps : unavailable; }), "m/s");
    Add(block, "boundaryCsMps", {n},
        Collect<double>(n, [&](auto i) { return validMedium(i) ? rows[i]->boundaryCsMps : unavailable; }), "m/s");
    Add(block, "boundaryRho", {n},
        Collect<double>(n, [&](auto i) { return validMedium(i) ? rows[i]->boundaryRho : unavailable; }), "native");
    Add(block, "rayPNorm", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rayPNorm; }), "native");
    Add(block, "rayQNorm", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rayQNorm; }), "native");
    Add(block, "rayP1", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rayP1; }), "native");
    Add(block, "rayP2", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rayP2; }), "native");
    Add(block, "rayQ1", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rayQ1; }), "native");
    Add(block, "rayQ2", {n}, Collect<double>(n, [&](auto i) { return rows[i]->rayQ2; }), "native");
    return block;
}

FastAcousticResultBlock Field(
    const std::complex<float>* values, std::vector<std::uint64_t> shape, const char* role, const char* quantity
)
{
    FastAcousticResultBlock block{FastAcousticBlockType::kField};
    block.metadata["role"] = role;
    block.metadata["quantity"] = quantity;
    std::size_t count = 1;
    for (const auto dimension : shape) {
        if (dimension && count > std::numeric_limits<std::size_t>::max() / dimension)
            throw std::length_error("声场结果长度溢出");
        count *= dimension;
    }
    if (count && !values)
        throw std::runtime_error("原核没有生成请求的声场");
    if (count > std::numeric_limits<std::size_t>::max() / 2)
        throw std::length_error("复声场长度溢出");
    shape.push_back(2);
    Add(block, "values", std::move(shape),
        Collect<float>(count * 2, [&](auto i) { return i % 2 ? values[i / 2].imag() : values[i / 2].real(); }));
    return block;
}

FastAcousticResultBlock ArrayBlock(const std::vector<TxArrayElement>& elements, std::size_t frequencies)
{
    FastAcousticResultBlock block{FastAcousticBlockType::kArray};
    block.metadata["frequency_count"] = frequencies;
    const auto n = elements.size();
    Add(block, "depth", {n}, Collect<double>(n, [&](auto i) { return elements[i].depth; }), "m");
    Add(block, "amplitude", {n}, Collect<double>(n, [&](auto i) { return elements[i].amplitude; }));
    Add(block, "phaseRad", {n}, Collect<double>(n, [&](auto i) { return elements[i].phaseRad; }), "rad");
    Add(block, "soundSpeed", {n}, Collect<double>(n, [&](auto i) { return elements[i].soundSpeed; }), "m/s");
    Add(block, "weight", {n, 2}, Collect<double>(n * 2, [&](auto i) {
            return i % 2 ? elements[i / 2].weight.imag() : elements[i / 2].weight.real();
        }));
    return block;
}
}  // namespace

FastAcousticResult BuildFastAcousticResult(const bhc_interface& interface, const FastAcousticLocalResult* tl)
{
    const auto& params = interface.getParams_const();
    const auto& output = interface.getOutput_const();
    FastAcousticResult result;
    result.numThreads = static_cast<std::uint32_t>(interface.getNumThreads());
    FastAcousticResultBlock metadata{FastAcousticBlockType::kMetadata};
    metadata.metadata = {
        {"num_threads", result.numThreads},
        {"source_count", params.Pos->NSz},
        {"depth_count", params.Pos->NRz_per_range},
        {"range_count", params.Pos->NRr},
        {"velocity", "not_computed"},
        {"eigen_association", "not_retained"},
        {"complex_order", "real_imag"},
        {"bounce_ray_count", output.Bounce_Ray_Count}
    };
    Add(metadata, "sourceDepths", {static_cast<std::uint64_t>(params.Pos->Sz.size())}, CopyVector(params.Pos->Sz), "m");
    Add(metadata, "receiverDepths", {static_cast<std::uint64_t>(params.Pos->Rz.size())}, CopyVector(params.Pos->Rz),
        "m");
    Add(metadata, "receiverRanges", {static_cast<std::uint64_t>(params.Pos->Rr.size())}, CopyVector(params.Pos->Rr),
        "m");
    Add(metadata, "launchAngles", {static_cast<std::uint64_t>(params.Angles->alpha.size())},
        CopyVector(params.Angles->alpha), "rad");
    result.blocks.push_back(std::move(metadata));
    const auto mode = params.Beam->RunType;
    const bool field = mode == Run_Mode::MODE_C_Coherent_TL || mode == Run_Mode::MODE_I_Incoherent_TL ||
                       mode == Run_Mode::MODE_S_SemiCoherent_TL;
    const bool arrivals = mode == Run_Mode::MODE_A_Arrivals || mode == Run_Mode::MODE_EA_EigenRay_Arrivals;
    const bool eigen = mode == Run_Mode::MODE_E_EigenRay || mode == Run_Mode::MODE_EA_EigenRay_Arrivals;
    const auto nz = static_cast<std::uint64_t>(params.Pos->NRz_per_range);
    const auto nr = static_cast<std::uint64_t>(params.Pos->NRr);
    const auto ns = static_cast<std::uint64_t>(params.Pos->NSz);
    if (tl) {
        FastAcousticResultBlock block{FastAcousticBlockType::kTl};
        block.metadata["selection"] = params.txVerticalArray.enable ? "vertical_array" : "first_source";
        Add(block, "TL", {nz, nr}, tl->TLout, "dB");
        result.blocks.push_back(std::move(block));
    }
    if (field && params.freqinfo->Nfreq == 1) {
        const char* quantity =
            mode == Run_Mode::MODE_C_Coherent_TL ? "normalized_complex_pressure" : "equivalent_amplitude";
        result.blocks.push_back(Field(output.u_AllSources, {ns, nz, nr}, "source_field", quantity));
        if (params.txVerticalArray.enable) {
            result.blocks.push_back(Field(output.u_VerticalArray.data(), {nz, nr}, "array_field", quantity));
            result.blocks.push_back(ArrayBlock(output.txArrayElements, 1));
        }
    }
    if (mode == Run_Mode::MODE_R_Ray)
        result.blocks.push_back(Rays(output.rayInfo, false, params.Angles->Nalpha));
    if (arrivals)
        result.blocks.push_back(Arrivals(output.arrInfo));
    if (eigen) {
        if (!output.eigenInfo.eigenRayInfo)
            throw std::runtime_error("本征声线结果缺失");
        result.blocks.push_back(Rays(*output.eigenInfo.eigenRayInfo, true, params.Angles->Nalpha));
    }
    if (params.reverbCompute.enableWithTL)
        result.blocks.push_back(Events(output.allReverbEventsFromTL, "tl_events", params));
    if (params.hfmReverbOutput || params.reverbRayOutput || params.reverbCompute.enableWithRay)
        result.blocks.push_back(Events(output.allReverbEventsFromRay, "ray_events", params));
    if (params.freqinfo->Nfreq > 1) {
        FastAcousticResultBlock block{FastAcousticBlockType::kBroadband};
        block.metadata["quantity"] = "weighted_mean_intensity";
        block.metadata["non_array_frequency_fields"] = "not_retained";
        Add(block, "intensity", {nz, nr}, output.broadbandIntensity);
        Add(block, "frequencies", {output.broadbandFrequencies.size()}, output.broadbandFrequencies, "Hz");
        Add(block, "weights", {output.broadbandWeights.size()}, output.broadbandWeights, "1");
        result.blocks.push_back(std::move(block));
        if (params.txVerticalArray.enable) {
            result.blocks.push_back(
                Field(output.u_VerticalArray.data(), {nz, nr}, "array_equivalent_field", "sqrt_mean_intensity_no_phase")
            );
            for (std::size_t f = 0; f < output.broadbandSourceFields.size(); ++f) {
                auto values = Field(
                    output.broadbandSourceFields[f].data(), {ns, nz, nr}, "frequency_source_field",
                    "native_frequency_field"
                );
                values.metadata["frequency_index"] = f;
                values.metadata["frequency_hz"] = output.broadbandFrequencies.at(f);
                result.blocks.push_back(std::move(values));
                auto weights = ArrayBlock(output.txArrayElementsByFrequency.at(f), 1);
                weights.metadata["frequency_index"] = f;
                result.blocks.push_back(std::move(weights));
            }
        }
    } else {
        result.blocks.front().metadata["frequency_hz"] = params.freqinfo->freq;
    }
    if (params.legacyRayCollisionOutput) {
        FastAcousticResultBlock block{FastAcousticBlockType::kCollisions};
        std::vector<std::uint64_t> offsets{0};
        std::vector<const RayCollison*> rows;
        for (const auto& group : output.allRayCollsions) {
            for (const auto& row : group)
                rows.push_back(&row);
            offsets.push_back(rows.size());
        }
        Add(block, "offsets", {offsets.size()}, offsets, "index");
        const auto n = rows.size();
        Add(block, "NumBotBnc", {n}, Collect<std::int32_t>(n, [&](auto i) { return rows[i]->NumBotBnc; }), "count");
        Add(block, "x1", {n}, Collect<double>(n, [&](auto i) { return rows[i]->x1; }), "m");
        Add(block, "z1", {n}, Collect<double>(n, [&](auto i) { return rows[i]->z1; }), "m");
        Add(block, "x2", {n}, Collect<double>(n, [&](auto i) { return rows[i]->x2; }), "m");
        Add(block, "z2", {n}, Collect<double>(n, [&](auto i) { return rows[i]->z2; }), "m");
        result.blocks.push_back(std::move(block));
    }
    return result;
}
