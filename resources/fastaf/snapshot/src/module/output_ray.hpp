#include "paramsBase.h"

#include <algorithm>

class output_Ray : public outputBase {
public:
    output_Ray(){};
    virtual ~output_Ray(){};

    virtual void Init(bhc_output &output)const override 
    {
        output.rayInfo.NRays = 0;
        output.rayInfo.MaxPointsPerRay = 0;
        output.rayInfo.RayPointCount = 0;
        output.rayInfo.rayResult = nullptr;
        output.rayInfo.RayMem = nullptr;
        //std::cout << "output_Ray::Init() is called" << std::endl;
    }

    virtual void Preprocess(parameters &params,bhc_output & output)const override 
    {
        RayInfo &rayInfo = output.rayInfo;
        rayInfo.NRays = GetNumJobs(params.Pos, params.Angles);
        rayInfo.MaxPointsPerRay = std::clamp(
            params.rayStorageMaxPointsPerRay, 2, MaxN);
    
        if (!output.rayInfo.rayResult) {
            output.rayInfo.rayResult = new RayResult[rayInfo.NRays];// 声线结果空间
        }
        if (!output.rayInfo.RayMem) {
            const size_t capacity = static_cast<size_t>(rayInfo.NRays) *
                static_cast<size_t>(rayInfo.MaxPointsPerRay);
            output.rayInfo.RayMem = new Ray2DPoint[capacity];//声线点内存
        }

        //std::cout<<"output_Ray:: Preprocess() is called"<<std::endl;
    }   

    virtual void ClearResults(parameters &input,bhc_output &output) const {
        RayInfo &rayInfo = output.rayInfo;
        for (int i = 0; i < rayInfo.NRays; ++i) {
            rayInfo.rayResult[i].Nsteps = 0;  
            rayInfo.rayResult[i].Ray = nullptr;
            rayInfo.rayResult[i].SrcDeclAngle = 0.0;
        }

        // 后续只读取每根声线的 [0, Nsteps)，工作线程会完整覆盖该区间；
        // 因此无需清零整个“声线数 × 点数上限”缓存。721 根声线时可避免大量无效写内存。

        // 重置计数器
        output.rayInfo.RayPointCount = 0;

    }


    virtual void Finalize(bhc_output & output) const override 
    {
        // 释放 RayMem
        if (output.rayInfo.RayMem != nullptr) {
            delete[] output.rayInfo.RayMem;
            output.rayInfo.RayMem = nullptr;
        }

        // 释放 rayResult 数组
        if (output.rayInfo.rayResult != nullptr) {
            delete[] output.rayInfo.rayResult;
            output.rayInfo.rayResult = nullptr;
        }

        // 清理其他成员
        output.rayInfo.RayPointCount = 0;
        output.rayInfo.NRays = 0;
        output.rayInfo.MaxPointsPerRay = 0;
    }




};



