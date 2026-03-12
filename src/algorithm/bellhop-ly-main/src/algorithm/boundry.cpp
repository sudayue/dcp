#include "boundry.h"
#include <algorithm>

void ComputeBdryTangentNormal(parameters& params)
{   

    // top
    for (size_t i = 0; i < params.NatiPts - 1; i++) {
        params.Top(i).t(0) = params.Top(i + 1).x(0) - params.Top(i).x(0);
        params.Top(i).t(1) = params.Top(i + 1).x(1) - params.Top(i).x(1);
        params.Top(i).Dx = params.Top(i).t(1) / params.Top(i).t(0);
        params.Top(i).Len = std::sqrt(std::pow(params.Top(i).t(0), 2) + std::pow(params.Top(i).t(1), 2));
        params.Top(i).t(0) /= params.Top(i).Len;
        params.Top(i).t(1) /= params.Top(i).Len;
        params.Top(i).n(0) = +params.Top(i).t(1);
        params.Top(i).n(1) = -params.Top(i).t(0);
    }

    if (is_Curve(params.atiType)) {
        for (size_t i = 1; i < params.NatiPts - 1; i++) {
            float sss = params.Top(i - 1).Len / (params.Top(i - 1).Len + params.Top(i).Len);
            sss = 0.5;
            params.Top(i).Nodet(0) = (1.0 - sss) * params.Top(i - 1).t(0) + sss * params.Top(i).t(0);
            params.Top(i).Nodet(1) = (1.0 - sss) * params.Top(i - 1).t(1) + sss * params.Top(i).t(1);
            params.Top(i).Noden(0) = +params.Top(i).Nodet(1);
            params.Top(i).Noden(1) = -params.Top(i).Nodet(0);
        }
        params.Top(0).Nodet(0) = 1.0;
        params.Top(0).Nodet(1) = 0.0;
        params.Top(params.NatiPts - 1).Nodet(0) = 1.0;
        params.Top(params.NatiPts - 1).Nodet(1) = 0.0;
        params.Top(0).Noden(0) = +0.0;
        params.Top(0).Noden(1) = -1.0;
        params.Top(params.NatiPts - 1).Nodet(0) = +0.0;
        params.Top(params.NatiPts - 1).Nodet(1) = -1.0;

        VectorXd phi(params.NatiPts); //创建phi

        for (size_t i = 0; i < params.NatiPts; i++) {
            phi(i) = std::atan2(params.Top(i).Nodet(1), params.Top(i).Nodet(0));
            if (i >= 1) {
                params.Top(i - 1).Kappa = (phi(i) - phi(i - 1)) / params.Top(i - 1).Len;
                params.Top(i - 1).Dxx = (params.Top(i).Dx - params.Top(i - 1).Dx) / (params.Top(i).x(0) - params.Top(i - 1).x(0));
                params.Top(i - 1).Dss = params.Top(i - 1).Dxx * std::pow(params.Top(i - 1).t(0), 3);
                params.Top(i - 1).Kappa = params.Top(i - 1).Dss;
            }
        }
    }
    else {
        for (size_t i = 0; i < params.NatiPts; i++) {
            params.Top(i).Kappa = 0.0;
        }
    }

    // bot  
    for (size_t i = 0; i < params.NbtyPts - 1; i++) {
        params.Bot(i).t(0) = params.Bot(i + 1).x(0) - params.Bot(i).x(0);
        params.Bot(i).t(1) = params.Bot(i + 1).x(1) - params.Bot(i).x(1);
        params.Bot(i).Dx = params.Bot(i).t(1) / params.Bot(i).t(0);
        params.Bot(i).Len = std::sqrt(std::pow(params.Bot(i).t(0), 2) + std::pow(params.Bot(i).t(1), 2));
        params.Bot(i).t(0) /= params.Bot(i).Len;
        params.Bot(i).t(1) /= params.Bot(i).Len;
        params.Bot(i).n(0) = -params.Bot(i).t(1);
        params.Bot(i).n(1) = +params.Bot(i).t(0);
    }
    if (is_Curve(params.btyType)) {
        for (size_t i = 1; i < params.NbtyPts - 1; i++) {
            float sss = params.Bot(i - 1).Len / (params.Bot(i - 1).Len + params.Bot(i).Len);
            sss = 0.5;
            params.Bot(i).Nodet(0) = (1.0 - sss) * params.Bot(i - 1).t(0) + sss * params.Bot(i).t(0);
            params.Bot(i).Nodet(1) = (1.0 - sss) * params.Bot(i - 1).t(1) + sss * params.Bot(i).t(1);
            params.Bot(i).Noden(0) = -params.Bot(i).Nodet(1);
            params.Bot(i).Noden(1) = +params.Bot(i).Nodet(0);
        }
        params.Bot(0).Nodet(0) = 1.0;
        params.Bot(0).Nodet(1) = 0.0;
        params.Bot(params.NbtyPts - 1).Nodet(0) = 1.0;
        params.Bot(params.NbtyPts - 1).Nodet(1) = 0.0;
        params.Bot(0).Noden(0) = -0.0;
        params.Bot(0).Noden(1) = +1.0;
        params.Bot(params.NbtyPts - 1).Nodet(0) = -0.0;
        params.Bot(params.NbtyPts - 1).Nodet(1) = +1.0;
        VectorXd phi(params.NbtyPts);

        for (size_t i = 0; i < params.NbtyPts; i++) {
            phi(i) = std::atan2(params.Bot(i).Nodet(1), params.Bot(i).Nodet(0));
            if (i >= 1) {
                params.Bot(i - 1).Kappa = (phi(i) - phi(i - 1)) / params.Bot(i - 1).Len;
                params.Bot(i - 1).Dxx = (params.Bot(i).Dx - params.Bot(i - 1).Dx) / (params.Bot(i).x(0) - params.Bot(i - 1).x(0));
                params.Bot(i - 1).Dss = params.Bot(i - 1).Dxx * std::pow(params.Bot(i - 1).t(0), 3);
                params.Bot(i - 1).Kappa = params.Bot(i - 1).Dss;
            }
        }
    }
    else {
        for (size_t i = 0; i < params.NbtyPts; i++) {
            params.Bot(i).Kappa = 0.0;
        }
    }

    // for(auto& pt:params.Bot)
    // {   
    //     std::cout<<"x:"<<pt.x.transpose()<<std::endl;
    //     std::cout<<"t:"<<pt.t.transpose()<<std::endl;
    //     std::cout<<"n:"<<pt.n.transpose()<<std::endl;
    //     std::cout<<"Nodet:"<<pt.Nodet.transpose()<<std::endl;
    //     std::cout<<"Noden:"<<pt.Noden.transpose()<<std::endl;
    //     std::cout<<"Kappa:"<<pt.Kappa<<std::endl;
    //     std::cout<<"DXX:"<<pt.Dxx<<std::endl;
    //     std::cout<<"DSS:"<<pt.Dss<<std::endl;
    // }



}

void GetTopSeg(const parameters& params, double r, int& i, Vector2d& rTopSeg)
{
    // getTopSeg logic goes here
    // ...
    i = 0;

    while (r > params.Top(i).x(0)) {
        i++;
        if (i >= params.NatiPts - 1)
            break;
    }
    i--;
    if (i >= 0 && i < params.NatiPts-1) {
        rTopSeg(0) = params.Top(i).x(0);
        rTopSeg(1) = params.Top(i+1).x(0);
    }
    else {
        // Ray outside defined boundary: clamp to valid segment to avoid index OOB crash
        std::cout<<"Top altimetry undefined above the ray"<<std::endl;
        i = (i < 0) ? 0 : std::max(0, params.NatiPts - 2);
        if (i >= 0 && i < params.NatiPts - 1) {
            rTopSeg(0) = params.Top(i).x(0);
            rTopSeg(1) = params.Top(i + 1).x(0);
        }
    }
}

void GetBotSeg(const parameters& params, double r, int& i, Vector2d& rBotSeg)
{
// getBotSeg logic goes here
    // ...
    i = 0;
    while (r > params.Bot(i).x(0)) {
        i++;
        if (i >= params.NbtyPts - 1)
            break;
    }
    i--;
    if (i >= 0 && i < params.NbtyPts-1) {
        rBotSeg(0) = params.Bot(i).x(0);
        rBotSeg(1) = params.Bot(i+1).x(0);
        
    }
    else {
        // Ray outside defined boundary: clamp to valid segment to avoid index OOB crash
        std::cout<<"bottom altimetry undefined above the ray"<<std::endl;
        i = (i < 0) ? 0 : std::max(0, params.NbtyPts - 2);
        if (i >= 0 && i < params.NbtyPts - 1) {
            rBotSeg(0) = params.Bot(i).x(0);
            rBotSeg(1) = params.Bot(i + 1).x(0);
        }
    }
}

bool is_Long(const bdryType_Mode& bdryType) //是否为长输入
{
    return bdryType == bdryType_Mode::MODE_CL_Curve_Long || bdryType == bdryType_Mode::MODE_LL_Curve_Long;
}
bool is_Short(const bdryType_Mode& bdryType)//是否为短输入
{
    return bdryType == bdryType_Mode::MODE_CS_Curve_Short || bdryType == bdryType_Mode::MODE_LS_Curve_Short;
} 
bool is_Curve(const bdryType_Mode& bdryType) //是否为曲线输入
{
    return bdryType == bdryType_Mode::MODE_CL_Curve_Long || bdryType == bdryType_Mode::MODE_CS_Curve_Short;
}
bool is_Linear(const bdryType_Mode& bdryType)  //是否为线性输入
{
    return bdryType == bdryType_Mode::MODE_LL_Curve_Long || bdryType == bdryType_Mode::MODE_LS_Curve_Short;
}