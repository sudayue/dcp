#include "paramsBase.h"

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
        rayInfo.MaxPointsPerRay = MaxN; // 设置最大点数
    
        if (!output.rayInfo.rayResult) {
            output.rayInfo.rayResult = new RayResult[rayInfo.NRays];// 声线结果空间
        }
        if (!output.rayInfo.RayMem) {
            output.rayInfo.RayMem = new Ray2DPoint[rayInfo.NRays * MaxN];//声线点内存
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

        // 如果 Ray2DPoint 是 POD 类型（plain old data），可以用 memset 清零
        if (rayInfo.RayMem != nullptr && rayInfo.NRays > 0 && rayInfo.MaxPointsPerRay > 0) {
            std::memset(rayInfo.RayMem, 0, rayInfo.NRays * rayInfo.MaxPointsPerRay * sizeof(Ray2DPoint));
        }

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





