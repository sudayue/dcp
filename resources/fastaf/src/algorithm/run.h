#ifndef RUN_H
#define RUN_H

#include "bhc_params.h"
#include "ThreadPool.h"
#include "util.h"
#include "trace.h"

//工具函数
void CompressRay(Ray2DPoint* ray, int& nsteps, int maxPoints);//压缩声线


//核函数
void RunRayWorker(const parameters&params,bhc_output &output,int taskID,Ray2DPoint *threadRayMemStart); //运行声线的核函数

void FieldWorker(const parameters&params,bhc_output &output,int taskID,
                std::complex<float> *U_threadMemStart, std::complex<float> *V_threadMemStart, std::complex<float> *H_threadMemStart);

void FieldWorker_arr(const parameters&params,bhc_output &output,int taskID,
                std::complex<float> *U_threadMemStart, std::complex<float> *V_threadMemStart, std::complex<float> *H_threadMemStart);

/**
 * @brief 将所有并行任务采集的混响碰撞事件顺序写入统一 CSV。
 *
 * 外层 vector 对应声线任务，内层 vector 对应该声线的碰撞序列。CSV 表头与
 * RN_models_V2::ReadReverbEventsCsvV2() 对齐；event_source 字段用于区分 TL/RAY。
 * 文件无法创建时抛出 std::runtime_error。
 */
// [相对10.06] includeHfmDynamics默认false，兼容旧事件CSV列；HFM显式导出时才追加带符号p/q分量。
void WriteReverbEventCsv(const std::string &filename,
                         const std::vector<std::vector<ReverbRayEvent>> &events,
                         bool includeHfmDynamics = false);

#endif // RUN_H
