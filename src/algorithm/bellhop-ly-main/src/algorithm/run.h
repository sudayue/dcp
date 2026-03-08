#ifndef RUN_H
#define RUN_H

#include "bhc_params.h"
#include "ThreadPool.h"
#include "util.h"
#include "trace.h"

//工具函数
void CompressRay(RayResult &Ray, const parameters &params);//压缩声线


//核函数
void RunRayWorker(const parameters&params,bhc_output &output,int taskID,Ray2DPoint *threadRayMemStart); //运行声线的核函数

void FieldWorker(const parameters&params,bhc_output &output,int taskID,
                std::complex<float> *U_threadMemStart, std::complex<float> *V_threadMemStart, std::complex<float> *H_threadMemStart);




#endif // RUN_H