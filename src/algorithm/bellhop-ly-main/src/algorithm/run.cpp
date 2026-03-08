#include "run.h"


void RunRayWorker(const parameters&params,bhc_output &output,int taskID,Ray2DPoint *threadRayMemStart) //运行声线的核函数
{   
    
    int Nsteps = -1;
    RayID rinit;
    if(!GetJobIndex(rinit, taskID, params.Pos, params.Angles)) return;

    bool isRefl = RayMainMode(rinit, threadRayMemStart, Nsteps, params);

    
    //复制声线结果到输出变量
    int p = __atomic_fetch_add(&output.rayInfo.RayPointCount,Nsteps,__ATOMIC_RELAXED); //总步数原子加法

    output.rayInfo.rayResult[taskID].Ray=  &output.rayInfo.RayMem[p]; // 取连续内存的位置

    memcpy(output.rayInfo.rayResult[taskID].Ray, threadRayMemStart, sizeof(Ray2DPoint) * Nsteps);

    output.rayInfo.rayResult[taskID].Nsteps = Nsteps;
    output.rayInfo.rayResult[taskID].SrcDeclAngle = rinit.SrcDeclAngle;

    CompressRay(output.rayInfo.rayResult[taskID], params);

    // std::cout<<"output:"<<taskID<<" ptr:"<<output.rayInfo.rayResult[taskID].ray<<std::endl;

    __atomic_fetch_add(&output.Bounce_Ray_Count, isRefl,__ATOMIC_RELAXED);
    
}



void FieldWorker(const parameters&params,bhc_output &output,int taskID,
    std::complex<float> *U_threadMemStart, std::complex<float> *V_threadMemStart, std::complex<float> *H_threadMemStart)
{
    RayID rinit;
    if(!GetJobIndex(rinit, taskID, params.Pos, params.Angles)) return;
    bool isRefl  = MainFieldMode(rinit, U_threadMemStart, V_threadMemStart, H_threadMemStart,
        &output.eigenInfo, output.arrInfo, params);
    
    
    //std::cout<<"output:"<<taskID<<" ptr:"<<U_threadMemStart<<std::endl;


    __atomic_fetch_add(&output.Bounce_Ray_Count, isRefl,__ATOMIC_RELAXED);
}






















void CompressRay(RayResult &Ray, const parameters &params)
{
    int n2 = 1;
    int iSkip = std::max(Ray.Nsteps/MaxN,1);

    for (int i = 1; i < Ray.Nsteps; i ++) {
        if(std::min(params.Bdry->Bot.HS.Depth - Ray.Ray[i].x.y(),
                   Ray.Ray[i].x.y() - params.Bdry->Top.HS.Depth) < float(0.2)
                   || (i%iSkip == 0 || i == Ray.Nsteps-1))
        {
            ++n2;
            Ray.Ray[n2-1].x = Ray.Ray[i].x;
        }
        
    }
    Ray.Nsteps = n2;
    //std::cout << "Ray.Nsteps = " << Ray.Nsteps << std::endl;
}








