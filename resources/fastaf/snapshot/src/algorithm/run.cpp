#include "run.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <memory>
#include <stdexcept>
#include <vector>


void RunRayWorker(const parameters&params,bhc_output &output,int taskID,Ray2DPoint *threadRayMemStart) //运行声线的核函数
{   
    
    int Nsteps = -1;
    RayID rinit;
    if(!GetJobIndex(rinit, taskID, params.Pos, params.Angles)) return;
    if (params.hfmReverbOutput) rinit.iFreq = 0; // HFM 明确仅单频；旧 GetJobIndex 未初始化该诊断索引

    bool isRefl = RayMainMode(rinit, threadRayMemStart, Nsteps, params);

    // 完整 Ray 轨迹只在 ReverbRay 或显式 Ray 事件模式下提取碰撞。必须先提取、
    // 后 CompressRay，因为普通声线压缩会删除部分碰撞邻域点。
    // [相对10.06] HFM从完整轨迹提取事件后才压缩声线缓存，防止反射邻域与水体样点丢失。
    const bool collectReverbWithRay = params.hfmReverbOutput || params.reverbRayOutput ||
        params.reverbCompute.enableWithRay;
    if (collectReverbWithRay)
    {
        std::vector<ReverbRayEvent> reverbEvents;
        ExtractReverbEventsFromRayPath(
            rinit, taskID, threadRayMemStart, Nsteps, params, reverbEvents,
            ReverbEventSource::MODE_RAY);
        if (taskID >= 0 &&
            static_cast<size_t>(taskID) < output.allReverbEventsFromRay.size())
        {
            output.allReverbEventsFromRay[static_cast<size_t>(taskID)] =
                std::move(reverbEvents);
        }
    }

    // 快速业务在写入总缓存前压缩线程内的完整轨迹。事件提取仍使用压缩前轨迹，
    // 因此 ReverbRay 不会丢失碰撞；普通 Ray 的上限为 MaxN，不触发压缩。
    CompressRay(
        threadRayMemStart, Nsteps, output.rayInfo.MaxPointsPerRay);

    //复制声线结果到输出变量
    int p = __atomic_fetch_add(&output.rayInfo.RayPointCount,Nsteps,__ATOMIC_RELAXED); //总步数原子加法

    output.rayInfo.rayResult[taskID].Ray=  &output.rayInfo.RayMem[p]; // 取连续内存的位置

    memcpy(output.rayInfo.rayResult[taskID].Ray, threadRayMemStart, sizeof(Ray2DPoint) * Nsteps);

    output.rayInfo.rayResult[taskID].Nsteps = Nsteps;
    output.rayInfo.rayResult[taskID].SrcDeclAngle = rinit.SrcDeclAngle;

    // std::cout<<"output:"<<taskID<<" ptr:"<<output.rayInfo.rayResult[taskID].ray<<std::endl;

    __atomic_fetch_add(&output.Bounce_Ray_Count, isRefl,__ATOMIC_RELAXED);
    
}

void WriteReverbEventCsv(const std::string &filename,
                         const std::vector<std::vector<ReverbRayEvent>> &events,
                         bool includeHfmDynamics)
{
    std::ofstream file(filename);
    if (!file.is_open())
    {
        throw std::runtime_error("Cannot open reverb event file: " + filename);
    }

    file << std::setprecision(12);
    file << "ray_id,event_index,source_index,frequency_index,frequency_hz,"
            "launch_angle_deg,event_source,boundary_type,range_m,depth_m,"
            "travel_time_s,path_length_m,grazing_angle_deg,amp_before,amp_after,"
            "one_way_tl_db,reflection_loss_db,phase_before_rad,phase_after_rad,"
            "num_top_bnc_before,num_bot_bnc_before,num_top_bnc_after,num_bot_bnc_after,"
            "incident_dir_r,incident_dir_z,normal_r,normal_z,tangent_r,tangent_z,"
            "c_local_mps,boundary_cp_mps,boundary_cs_mps,boundary_rho,ray_p_norm,ray_q_norm";
    if (includeHfmDynamics) file << ",ray_p1,ray_p2,ray_q1,ray_q2";
    file << '\n';

    // 按“任务/声线 -> 该声线事件顺序”展开，确保同一声线内的 event_index
    // 保持传播先后关系。RN_models_V2 按表头名读取，不依赖固定列下标。
    for (const auto &rayEvents : events)
    {
        for (const auto &event : rayEvents)
        {
            const char *sourceName =
                event.source == ReverbEventSource::MODE_TL ? "TL" :
                (event.source == ReverbEventSource::MODE_RAY ? "RAY" : "NONE");
            file << event.rayId << ',' << event.eventIndex << ','
                 << event.sourceIndex << ',' << event.frequencyIndex << ','
                 << event.frequencyHz << ',' << event.launchAngleDeg << ','
                 << sourceName << ','
                 << event.boundaryType << ',' << event.rangeM << ',' << event.depthM << ','
                 << event.travelTimeS << ',' << event.pathLengthM << ','
                 << event.grazingAngleDeg << ',' << event.ampBefore << ','
                 << event.ampAfter << ',' << event.oneWayTLDb << ','
                 << event.reflectionLossDb << ',' << event.phaseBeforeRad << ','
                 << event.phaseAfterRad << ',' << event.numTopBncBefore << ','
                 << event.numBotBncBefore << ',' << event.numTopBncAfter << ','
                 << event.numBotBncAfter << ',' << event.incidentDirR << ','
                 << event.incidentDirZ << ',' << event.normalR << ',' << event.normalZ << ','
                 << event.tangentR << ',' << event.tangentZ << ',' << event.cLocalMps << ','
                 << event.boundaryCpMps << ',' << event.boundaryCsMps << ','
                 << event.boundaryRho << ',' << event.rayPNorm << ',' << event.rayQNorm;
            if (includeHfmDynamics) file << ',' << event.rayP1 << ',' << event.rayP2 << ',' << event.rayQ1 << ',' << event.rayQ2;
            file << '\n';
        }
    }
}



void FieldWorker(const parameters&params,bhc_output &output,int taskID,
    std::complex<float> *U_threadMemStart, std::complex<float> *V_threadMemStart, std::complex<float> *H_threadMemStart)
{
    RayID rinit;
    std::vector<ReverbRayEvent> reverbEvents;
    if(!GetJobIndex(rinit, taskID, params.Pos, params.Angles)) return;
    // 普通 C/I/S 下该开关为 false，并向 MainFieldMode 传入 nullptr；组合模式下
    // 复用本次声场追迹同步收集事件，不再额外执行一次 RayMainMode。
    const bool collectReverbWithTL = params.reverbCompute.enableWithTL;
    const bool collectLegacyCollisions = params.legacyRayCollisionOutput;
    std::unique_ptr<std::vector<RayCollison>> legacyRayCollisions;
    if (collectLegacyCollisions)
    {
        legacyRayCollisions = std::make_unique<std::vector<RayCollison>>();
    }
    bool isRefl  = MainFieldMode(rinit, U_threadMemStart, V_threadMemStart, H_threadMemStart,
        &output.eigenInfo, output.arrInfo, params,
        legacyRayCollisions.get(),
        collectReverbWithTL ? &reverbEvents : nullptr,
        taskID);
    
    
    //std::cout<<"output:"<<taskID<<" ptr:"<<U_threadMemStart<<std::endl;
    if (collectLegacyCollisions && taskID >= 0 &&
        static_cast<size_t>(taskID) < output.allRayCollsions.size())
    {
        output.allRayCollsions[static_cast<size_t>(taskID)] =
            std::move(*legacyRayCollisions);
    }
    if (collectReverbWithTL &&
        taskID >= 0 &&
        static_cast<size_t>(taskID) < output.allReverbEventsFromTL.size())
    {
        output.allReverbEventsFromTL[static_cast<size_t>(taskID)] =
            std::move(reverbEvents);
    }
    __atomic_fetch_add(&output.Bounce_Ray_Count, isRefl,__ATOMIC_RELAXED);
}


void FieldWorker_arr(const parameters&params,bhc_output &output,int taskID,
                std::complex<float> *U_threadMemStart, std::complex<float> *V_threadMemStart, std::complex<float> *H_threadMemStart)
{
    RayID rinit;
    if(!GetJobIndex(rinit, taskID, params.Pos, params.Angles)) return;
    bool isRefl  = MainFieldMode(rinit, U_threadMemStart, V_threadMemStart, H_threadMemStart,
        &output.eigenInfo, output.arrInfo, params, nullptr, nullptr, taskID);
    __atomic_fetch_add(&output.Bounce_Ray_Count, isRefl,__ATOMIC_RELAXED);
}



void CompressRay(Ray2DPoint* ray, int& nsteps, int maxPoints)
{
    if (ray == nullptr || nsteps <= 0)
    {
        nsteps = 0;
        return;
    }

    maxPoints = std::clamp(maxPoints, 2, MaxN);
    if (nsteps <= maxPoints) return;

    auto verticalSign = [](double value) {
        constexpr double epsilon = 1.0e-10;
        return value > epsilon ? 1 : (value < -epsilon ? -1 : 0);
    };

    // 自主反转和边界碰撞必须保留，否则稀疏折线会直接跨过声线拐点。
    std::vector<int> critical;
    critical.reserve(static_cast<size_t>(maxPoints));
    critical.push_back(0);
    int previousVerticalSign = verticalSign(ray[0].t(1));
    for (int i = 1; i < nsteps - 1; ++i)
    {
        const int currentVerticalSign = verticalSign(ray[i].t(1));
        const bool directionChanged =
            previousVerticalSign != 0 && currentVerticalSign != 0 &&
            previousVerticalSign != currentVerticalSign;
        const bool bounceChanged =
            ray[i].NumTopBnc != ray[i - 1].NumTopBnc ||
            ray[i].NumBotBnc != ray[i - 1].NumBotBnc;
        if (directionChanged || bounceChanged) critical.push_back(i);
        if (currentVerticalSign != 0) previousVerticalSign = currentVerticalSign;
    }
    critical.push_back(nsteps - 1);

    if (static_cast<int>(critical.size()) > maxPoints)
    {
        std::vector<int> reduced;
        reduced.reserve(static_cast<size_t>(maxPoints));
        for (int k = 0; k < maxPoints; ++k)
        {
            const size_t index = static_cast<size_t>(std::llround(
                static_cast<double>(k) * static_cast<double>(critical.size() - 1) /
                static_cast<double>(maxPoints - 1)));
            reduced.push_back(critical[index]);
        }
        critical = std::move(reduced);
    }

    std::vector<int> selected = critical;
    const int remaining = maxPoints - static_cast<int>(selected.size());
    if (remaining > 0)
    {
        const double spacing = static_cast<double>(nsteps - 1) /
            static_cast<double>(remaining + 1);
        for (int k = 1; k <= remaining; ++k)
        {
            selected.push_back(std::clamp(
                static_cast<int>(std::llround(k * spacing)), 1, nsteps - 2));
        }
    }

    std::sort(selected.begin(), selected.end());
    selected.erase(std::unique(selected.begin(), selected.end()), selected.end());
    int writeIndex = 0;
    for (const int sourceIndex : selected)
    {
        // 完整复制 t、q、Amp 和反弹计数，供会聚区与反弹区分析继续使用。
        ray[writeIndex++] = ray[sourceIndex];
    }
    nsteps = writeIndex;
}
