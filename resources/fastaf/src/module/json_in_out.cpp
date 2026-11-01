#ifndef BELLHOPLY_JSON_IN_OUT_HPP
#define BELLHOPLY_JSON_IN_OUT_HPP

//关于json的脚本，外挂到这里，避免耦合度过高
#include "bhc_params.h"
#include "bhc_interface.h"
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

//角度
void bhc_interface::angles_to_json(bhc_json& out) const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    //角度
    if(params.Angles->is_Linspace) //这种都有个插值符号用于判断的
    {
        out["Angles"]["Start"] = float(params.Angles->alpha(0)*RadDeg);
        out["Angles"]["End"] = float(params.Angles->alpha(params.Angles->Nalpha-1)*RadDeg);
        out["Angles"]["NumRays"] = params.Angles->Nalpha;
    }
    else
    {
        bhc_json anglesArray;
        for (size_t i = 0; i < params.Angles->alpha.size(); ++i) {
            anglesArray[i] = float(params.Angles->alpha(i)*RadDeg); //写入数组
        }
        out["Angles"] = anglesArray;
    }


}

void bhc_interface::json_to_angles(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用
    // 检查 JSON 是否包含 "发射角" 键
    if (in.contains("Angles")) {
        const auto& anglesJson = in["Angles"];

        // 判断是等间距角度还是自定义角度序列
        if (anglesJson.contains("Start") && anglesJson.contains("End") && anglesJson.contains("NumRays")) {
            // 等间距角度

            float startAngle = anglesJson["Start"].get<float>(); // 开始角度
            float endAngle = anglesJson["End"].get<float>();   // 结束角度
            size_t numRays = anglesJson["NumRays"].get<size_t>(); // 声线数
            this->set_Angle(startAngle,endAngle,numRays); // 设置角度
        } else {
            // 自定义角度序列
            params.Angles->is_Linspace = false;

            const auto& anglesArray = anglesJson.get<bhc_json::array_t>();
            VectorXd angles(anglesArray.size());

            for (size_t i = 0; i < anglesArray.size(); ++i) {
                // angles(i) = anglesArray[i].get<float>() / RadDeg; // 转换为弧度
                angles(i) = anglesArray[i].get<float>();
            }
            this->set_Angle(angles); // 设置角度
        }
    } else {
        throw std::invalid_argument("物理 JSON 缺少 Angles");
    }

}


//位置
void bhc_interface::positions_to_json(bhc_json& out)const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    //距离
    if(params.Pos->is_Linspace_Rr) //这种都有个插值符号用于判断的
    {
        out["RecvRange"]["Start"] = params.Pos->Rr(0);
        out["RecvRange"]["End"] = params.Pos->Rr(params.Pos->NRr-1);
        out["RecvRange"]["NRr"] = params.Pos->NRr;
    }
    else
    {
        bhc_json RrArray;
        for (size_t i = 0; i < params.Pos->Rr.size(); ++i) {
            RrArray[i] = params.Pos->Rr(i); //写入数组
        }
        out["RecvRange"] = RrArray;
    }
    //深度
    if(params.Pos->is_Linspace_Rz) //这种都有个插值符号用于判断的
    {
        out["RecvDepth"]["Start"] = params.Pos->Rz(0);
        out["RecvDepth"]["End"] = params.Pos->Rz(params.Pos->NRz_per_range-1);
        out["RecvDepth"]["NRz"] = params.Pos->NRz;
    }
    else
    {
        bhc_json RzArray;
        for (size_t i = 0; i < params.Pos->Rz.size(); ++i) {
            RzArray[i] = params.Pos->Rz(i); //写入数组
        }
        out["RecvDepth"] = RzArray;
    }
    //声源深度
    if(params.Pos->is_Linspace_Sz) //这种都有个插值符号用于判断的
    {
        out["SrcDepth"]["Start"] = params.Pos->Rz(0);
        out["SrcDepth"]["End"] = params.Pos->Rz(params.Pos->NRz_per_range-1);
        out["SrcDepth"]["NSz"] = params.Pos->NRz_per_range;
    }
    else
    {
        bhc_json SzArray;
        for (size_t i = 0; i < params.Pos->Sz.size(); ++i) {
            SzArray[i] = params.Pos->Sz(i); //写入数组
        }
        out["SrcDepth"] = SzArray;
    }

}

void bhc_interface::json_to_positions(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用

    // 原核接收轴使用 int 维度；在窄化和 Eigen 分配之前接纳非空、可表示的输入。
    const auto receiverCount = [](const bhc_json& value, const char* field) -> int {
        if (!value.is_number_integer()) {
            throw std::invalid_argument(std::string(field) + " 必须为正整数");
        }
        if (value.is_number_unsigned() &&
            value.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            throw std::invalid_argument(std::string(field) + " 超过原核维度可表示范围");
        }
        const auto count = value.get<std::int64_t>();
        if (count <= 0 || count > std::numeric_limits<int>::max()) {
            throw std::invalid_argument(std::string(field) + " 必须为原核维度可表示的正整数");
        }
        return static_cast<int>(count);
    };
    const auto receiverValues = [](const bhc_json& value, const char* field) -> const bhc_json::array_t& {
        const auto& values = value.get_ref<const bhc_json::array_t&>();
        if (values.empty() || values.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            throw std::invalid_argument(std::string(field) + " 必须为非空且维度可表示的数组");
        }
        return values;
    };

    // 水平接收器
    if (in.contains("RecvRange")) {
        const auto& RrJson = in["RecvRange"];

        if (RrJson.contains("Start") && RrJson.contains("End") && RrJson.contains("NRr")) {
            // 等间距距离

            double start = RrJson["Start"].get<double>();
            double end = RrJson["End"].get<double>();
            const int num = receiverCount(RrJson["NRr"], "RecvRange.NRr");
            this->set_Rr(start,end,num,false); // 设置水平接收器距离
            
        } else {
            // 自定义距离序列
            const auto& RrArray = receiverValues(RrJson, "RecvRange");
            VectorXd Rr(RrArray.size());

            for (size_t i = 0; i < RrArray.size(); ++i) {
                Rr(i) = RrArray[i].get<double>();
            }
            this->set_Rr(Rr,false); // 设置水平接收器距离
        }
    }

    // 垂直接收器
    if (in.contains("RecvDepth")) {
        const auto& RzJson = in["RecvDepth"];

        if (RzJson.contains("Start") && RzJson.contains("End") && RzJson.contains("NRz")) {

            double start = RzJson["Start"].get<double>();
            double end = RzJson["End"].get<double>();
            const int num = receiverCount(RzJson["NRz"], "RecvDepth.NRz");
            this->set_Rz(start,end,num); // 设置垂直接收器深度
            
        } else {
            // 自定义深度序列
            const auto& RzArray = receiverValues(RzJson, "RecvDepth");
            VectorXd Rz(RzArray.size());

            for (size_t i = 0; i < RzArray.size(); ++i) {
                Rz(i) = RzArray[i].get<double>();
            }
            this->set_Rz(Rz); // 设置垂直接收器深度
        }
    }

    // 声源深度
    if (in.contains("SrcDepth")) {
        const auto& SzJson = in["SrcDepth"];

        if (SzJson.contains("Start") && SzJson.contains("End") && SzJson.contains("NSz")) {

            double start = SzJson["Start"].get<double>();
            double end = SzJson["End"].get<double>();
            size_t num = SzJson["NSz"].get<size_t>();
            this->set_Sz(start,end,num);
            
        } else {
        
            const auto& SzArray = SzJson.get<bhc_json::array_t>();
            VectorXd Sz(SzArray.size());
            for (size_t i = 0; i < SzArray.size(); ++i) {
                Sz(i) = SzArray[i].get<double>();
            }
            this->set_Sz(Sz);
        }
    }
}



//SSP
void bhc_interface::ssp_to_json(bhc_json& out) const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    bhc_json sspZ,sspC,sspAlphaI,sspBetaI,sspBetaR,sspRho;
    for(size_t i=0;i<params.SSP->z.size();i++)
    {
        sspZ[i] = params.SSP->z(i); //写入数组
        sspC[i] = params.SSP->alphaR(i); //写入数组
        sspAlphaI[i] = params.SSP->alphaI(i); //写入数组
        sspBetaI[i] = params.SSP->betaI(i); //写入数组
        sspBetaR[i] = params.SSP->betaR(i); //写入数组
        sspRho[i] = params.SSP->rho(i); //写入数组

    }
    out["SSP"]["Dim1"]["Depth"] = sspZ; //写入数组
    out["SSP"]["Dim1"]["C"] = sspC; //写入数组
    out["SSP"]["Dim1"]["BetaR"] = sspBetaR; //写入数组
    out["SSP"]["Dim1"]["AlphaI"] = sspAlphaI; //写入数组
    out["SSP"]["Dim1"]["BetaI"] = sspBetaI; //写入数组
    out["SSP"]["Dim1"]["Density"] = sspRho; //写入数组

    bhc_json sspC_2D = bhc_json::array();
    bhc_json sspDistance = bhc_json::array();
    if(params.SSP->is_2D)
    {   
        for(size_t i=0;i<params.SSP->z.size();i++)
        {
            for(size_t j=0;j<params.SSP->Seg.r.size();j++)
            {
                sspC_2D[i][j] = params.SSP->alphaR(i,j); //写入数组
                
            }
        }
        for(size_t i=0;i<params.SSP->Seg.r.size();i++)
        {
            sspDistance[i] = params.SSP->Seg.r(i); //写入数组
            
        }
    }
    out["SSP"]["Dim2"]["C2D"] = sspC_2D; //写入数组
    out["SSP"]["Dim2"]["Distance"] = sspDistance; //写入数组


    switch(params.SSP->AttenUnit)
    {
        case Atten_Mode::MODE_F_dB_per_m_kHz:
            out["SSP"]["AttnUnit"] = "dB/m/kHz";
            break;
        case Atten_Mode::MODE_L_params_lose:
            out["SSP"]["AttnUnit"] = "Params_Lose";
            break;
        case Atten_Mode::MODE_M_dB_per_m:
            out["SSP"]["AttnUnit"] = "dB/m";
            break;
        case Atten_Mode::MODE_N_Nepers_per_m:
            out["SSP"]["AttnUnit"] = "Nepers/m";
            break;
        case Atten_Mode::MODE_Q_Quality_Factor:
            out["SSP"]["AttnUnit"] = "Quality_Factor";
            break;
            case Atten_Mode::MODE_W_db_per_lambda:
            out["SSP"]["AttnUnit"] = "dB/lambda";
            break;
        default:
            out["SSP"]["AttnUnit"] = "dB/lambda";
            break;
    }
    switch(params.SSP->Type)
    {
        case SSP_Mode::MODE_N_n2Linear:
            out["SSP"]["interpType"] = "n2Linear";
            break;
            case SSP_Mode::MODE_C_cLinear:
            out["SSP"]["interpType"] = "cLinear";
            break;
        case SSP_Mode::MODE_P_cPCHIP:
            out["SSP"]["interpType"] = "cPCHIP";
            break;
        case SSP_Mode::MODE_S_cCubic:
            out["SSP"]["interpType"] = "cCubic";
            break;
            case SSP_Mode::MODE_A_Analytic:
            out["SSP"]["interpType"] = "Analytic";
            break;
        case SSP_Mode::MODE_Q_Quad:
            out["SSP"]["interpType"] = "Quad";
            break;
        default:
        out["SSP"]["interpType"] = "n2Linear";
        break;
    }

}
void bhc_interface::json_to_ssp(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用

    // 检查 JSON 是否包含 "声速剖面" 键
    if (in.contains("SSP")) {
        const auto& sspJson = in["SSP"];

        VectorXd sspZ2D; // 2D声速剖面深度序列
        // 一维声速剖面
        if (sspJson.contains("Dim1")) {
            const auto& ssp1DJson = sspJson["Dim1"];

            // 深度序列
            const auto& sspZArray = ssp1DJson["Depth"].get<bhc_json::array_t>();
            VectorXd sspZ(sspZArray.size());
            sspZ2D.resize(sspZ.size()); //复制给2D声速剖面
            for (size_t i = 0; i < sspZArray.size(); ++i) {
                sspZ(i) = sspZArray[i].get<double>();
            }
            sspZ2D = sspZ; //复制给2D声速剖面
            // 声速序列
            const auto& sspCArray = ssp1DJson["C"].get<bhc_json::array_t>();
            VectorXd sspC(sspCArray.size());
            for (size_t i = 0; i < sspCArray.size(); ++i) {
                sspC(i) = sspCArray[i].get<double>();
            }

            // 横波速度序列
            const auto& sspBetaRArray = ssp1DJson["BetaR"].get<bhc_json::array_t>();
            VectorXd sspBetaR(sspBetaRArray.size());
            for (size_t i = 0; i < sspBetaRArray.size(); ++i) {
                sspBetaR(i) = sspBetaRArray[i].get<double>();
            }

            // 纵波衰减系数序列
            const auto& sspAlphaIArray = ssp1DJson["AlphaI"].get<bhc_json::array_t>();
            VectorXd sspAlphaI(sspAlphaIArray.size());
            for (size_t i = 0; i < sspAlphaIArray.size(); ++i) {
                sspAlphaI(i) = sspAlphaIArray[i].get<double>();
            }

            // 横波衰减系数序列
            const auto& sspBetaIArray = ssp1DJson["BetaI"].get<bhc_json::array_t>();
            VectorXd sspBetaI(sspBetaIArray.size());
            for (size_t i = 0; i < sspBetaIArray.size(); ++i) {
                sspBetaI(i) = sspBetaIArray[i].get<double>();
            }

            // 密度序列
            const auto& sspRhoArray = ssp1DJson["Density"].get<bhc_json::array_t>();
            VectorXd sspRho(sspRhoArray.size());
            for (size_t i = 0; i < sspRhoArray.size(); ++i) {
                sspRho(i) = sspRhoArray[i].get<double>();
            }
            SSP_1D ssp1D;
            ssp1D.alphaR = sspC;
            ssp1D.alphaI = sspAlphaI;
            ssp1D.betaI = sspBetaI;
            ssp1D.betaR = sspBetaR;
            ssp1D.rho = sspRho;
            ssp1D.z = sspZ;  
            this->set_SSP_1D(ssp1D); // 设置一维声速剖面
        }

        // 二维声速剖面
        if (sspJson.contains("Dim2")) {
            const auto& ssp2DJson = sspJson["Dim2"];

            // 声速矩阵
            const auto& sspC2DArray = ssp2DJson["C2D"].get<bhc_json::array_t>();
            if (sspC2DArray.size() > 0) {
                params.SSP->is_2D = true;
                MatrixXd sspMat(sspC2DArray.size(), sspC2DArray[0].size());
                for (size_t i = 0; i < sspC2DArray.size(); ++i) {
                    for (size_t j = 0; j < sspC2DArray[i].size(); ++j) {
                        sspMat(i, j) = sspC2DArray[i][j].get<double>();
                    }
                }

                // 距离序列
                const auto& sspDistanceArray = ssp2DJson["Distance"].get<bhc_json::array_t>();
                VectorXd sspDistance(sspDistanceArray.size());
                for (size_t i = 0; i < sspDistanceArray.size(); ++i) {
                    sspDistance(i) = sspDistanceArray[i].get<double>();
                }
                SSP_2D ssp2D;
                ssp2D.cMat = sspMat;
                ssp2D.z = sspZ2D;
                ssp2D.rList = sspDistance;
                this->set_SSP_2D(ssp2D);
            }
            
        }

        // 衰减单位
        if (sspJson.contains("Thorp") && sspJson["Thorp"].get<bool>()){
            if (sspJson.contains("AttnUnit")) {
                std::string attenUnit = sspJson["AttnUnit"].get<std::string>();
                if (attenUnit == "dB/m/kHz") {
                    this->set_AttenUnit(Atten_Mode::MODE_FT_dB_per_m_kHz);
                } else if (attenUnit == "Params_Lose") {
                    this->set_AttenUnit(Atten_Mode::MODE_LT_params_lose);
                } else if (attenUnit == "dB/m") {
                    this->set_AttenUnit(Atten_Mode::MODE_MT_dB_per_m);
                } else if (attenUnit == "Nepers/m") {
                    this->set_AttenUnit(Atten_Mode::MODE_NT_Nepers_per_m);
                } else if (attenUnit == "Quality_Factor") {
                    this->set_AttenUnit(Atten_Mode::MODE_QT_Quality_Factor);
                } else if (attenUnit == "dB/lambda") {
                    this->set_AttenUnit(Atten_Mode::MODE_WT_db_per_lambda);
                } else {
                    this->set_AttenUnit(Atten_Mode::MODE_WT_db_per_lambda);
                }
            }
        }
        else if(sspJson.contains("Franc_Garr") && sspJson["Franc_Garr"].get<bool>()){
            if (sspJson.contains("AttnUnit")) {
                std::string attenUnit = sspJson["AttnUnit"].get<std::string>();
                if (attenUnit == "dB/m/kHz") {
                    this->set_AttenUnit(Atten_Mode::MODE_FF_dB_per_m_kHz);
                } else if (attenUnit == "Params_Lose") {
                    this->set_AttenUnit(Atten_Mode::MODE_LF_params_lose);
                } else if (attenUnit == "dB/m") {
                    this->set_AttenUnit(Atten_Mode::MODE_MF_dB_per_m);
                } else if (attenUnit == "Nepers/m") {
                    this->set_AttenUnit(Atten_Mode::MODE_NF_Nepers_per_m);
                } else if (attenUnit == "Quality_Factor") {
                    this->set_AttenUnit(Atten_Mode::MODE_QF_Quality_Factor);
                } else if (attenUnit == "dB/lambda") {
                    this->set_AttenUnit(Atten_Mode::MODE_WF_db_per_lambda);
                } else {
                    this->set_AttenUnit(Atten_Mode::MODE_WF_db_per_lambda);
                }
            }
        }
        else{
            if (sspJson.contains("AttnUnit")) {
                std::string attenUnit = sspJson["AttnUnit"].get<std::string>();
                if (attenUnit == "dB/m/kHz") {
                    this->set_AttenUnit(Atten_Mode::MODE_F_dB_per_m_kHz);
                } else if (attenUnit == "Params_Lose") {
                    this->set_AttenUnit(Atten_Mode::MODE_L_params_lose);
                } else if (attenUnit == "dB/m") {
                    this->set_AttenUnit(Atten_Mode::MODE_M_dB_per_m);
                } else if (attenUnit == "Nepers/m") {
                    this->set_AttenUnit(Atten_Mode::MODE_N_Nepers_per_m);
                } else if (attenUnit == "Quality_Factor") {
                    this->set_AttenUnit(Atten_Mode::MODE_Q_Quality_Factor);
                } else if (attenUnit == "dB/lambda") {
                    this->set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);
                } else {
                    this->set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);
                }
            }
        }

        // 插值类型
        if (sspJson.contains("interpType")) {
            std::string interpType = sspJson["interpType"].get<std::string>();
            if (interpType == "n2Linear") {
                this->set_SSP_mode(SSP_Mode::MODE_N_n2Linear);
            } else if (interpType == "cLinear") {
                this->set_SSP_mode(SSP_Mode::MODE_C_cLinear);
            } else if (interpType == "cPCHIP") {
                this->set_SSP_mode(SSP_Mode::MODE_P_cPCHIP);
            } else if (interpType == "cCubic") {
                this->set_SSP_mode(SSP_Mode::MODE_S_cCubic);
            } else if (interpType == "Analytic") {
                this->set_SSP_mode(SSP_Mode::MODE_A_Analytic);
            } else if (interpType == "Quad") {
                this->set_SSP_mode(SSP_Mode::MODE_Q_Quad);
            } else {
                params.SSP->Type = SSP_Mode::MODE_N_n2Linear; // 默认值
            }
        }
    }
}



// 边界
void bhc_interface::boundary_to_json(bhc_json& out)const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    //海面类型
    switch (params.Bdry->Top.HS.BC)
    {
        case BC_Mode::MODE_A_Half_space:
            out["Boudnary"]["Surface"]["type"] = "halfspace";
            out["Boudnary"]["Surface"]["halfspace"]["Depth"] = params.Bdry->Top.HS.Depth;
            out["Boudnary"]["Surface"]["halfspace"]["AlphaR"] = params.Bdry->Top.HS.alphaR;
            out["Boudnary"]["Surface"]["halfspace"]["AlphaI"] = params.Bdry->Top.HS.alphaI;
            out["Boudnary"]["Surface"]["halfspace"]["BetaR"] = params.Bdry->Top.HS.betaR;
            out["Boudnary"]["Surface"]["halfspace"]["BetaI"] = params.Bdry->Top.HS.betaI;
            out["Boudnary"]["Surface"]["halfspace"]["Density"] = params.Bdry->Top.HS.rho;
            break;
        case BC_Mode::MODE_R_Rigid:
            out["Boudnary"]["Surface"]["type"] = "rigid";
            break;
        case BC_Mode::MODE_V_Vacuum:
            out["Boudnary"]["Surface"]["type"] = "vacuum";
            break;
        case BC_Mode::MODE_F_File:
            out["Boudnary"]["Surface"]["type"] = "file";
            break;
        case BC_Mode::MODE_G_Grain:
             out["Boudnary"]["Surface"]["type"] = "grain";
            break;
        default:
            out["Boudnary"]["Surface"]["type"] = "vacuum";
            break;
    }

    switch (params.atiType)
    {
        case bdryType_Mode::MODE_NONE:
            out["Boudnary"]["Surface"]["InputType"] = "None";
            break;
        case bdryType_Mode::MODE_CS_Curve_Short:
            out["Boudnary"]["Surface"]["InputType"] = "Curve";
            break;
        default:
            out["Boudnary"]["Surface"]["InputType"] = "Linear";
            break;
    }
    //设置ati
    bhc_json ati_r = bhc_json::array();
    bhc_json ati_z = bhc_json::array();
    if(params.NatiPts !=2)
    {
        for(size_t i=0;i<params.NatiPts-1;i++)
        {     
            ati_r[i] = params.Top(i+1).x.x();
            ati_z[i] = params.Top(i+1).x.y();
        }
    }
    out["Boudnary"]["Surface"]["Shape"]["Distance"] = ati_r;
    out["Boudnary"]["Surface"]["Shape"]["Depth"] = ati_z;

    //海底类型
    switch (params.Bdry->Bot.HS.BC)
    {
        case BC_Mode::MODE_A_Half_space:
            out["Boudnary"]["Bottom"]["type"] = "halfspace";
            out["Boudnary"]["Bottom"]["halfspace"]["Depth"] = params.Bdry->Bot.HS.Depth;
            out["Boudnary"]["Bottom"]["halfspace"]["AlphaR"] = params.Bdry->Bot.HS.alphaR;
            out["Boudnary"]["Bottom"]["halfspace"]["AlphaI"] = params.Bdry->Bot.HS.alphaI;
            out["Boudnary"]["Bottom"]["halfspace"]["BetaR"] = params.Bdry->Bot.HS.betaR;
            out["Boudnary"]["Bottom"]["halfspace"]["BetaI"] = params.Bdry->Bot.HS.betaI;
            out["Boudnary"]["Bottom"]["halfspace"]["Density"] = params.Bdry->Bot.HS.rho;
            break;
        case BC_Mode::MODE_R_Rigid:
            out["Boudnary"]["Bottom"]["type"] = "rigid";
            break;
        case BC_Mode::MODE_V_Vacuum:
            out["Boudnary"]["Bottom"]["type"] = "vacuum";
            break;
        case BC_Mode::MODE_F_File:
            out["Boudnary"]["Bottom"]["type"] = "file";
            break;
        case BC_Mode::MODE_G_Grain:
            out["Boudnary"]["Bottom"]["type"] = "grain";    
            break;
        default:
            out["Boudnary"]["Bottom"]["type"] = "vacuum";
            break;
    }



    switch (params.btyType)
    {
        case bdryType_Mode::MODE_NONE:
            out["Boudnary"]["Bottom"]["InputType"] = "None";
            break;
        case bdryType_Mode::MODE_CS_Curve_Short:
            out["Boudnary"]["Bottom"]["InputType"] = "Curve";
            break;
        case bdryType_Mode::MODE_LS_Curve_Short:
            out["Boudnary"]["Bottom"]["InputType"] = "Linear";
            break;
    }
    //设置bty
    bhc_json bty_r = bhc_json::array();
    bhc_json bty_z = bhc_json::array();

    if(params.NbtyPts !=2)
    {
        for(size_t i=0;i<params.NbtyPts-1;i++)
        {     
            ati_r[i] = params.Bot(i+1).x.x();
            ati_z[i] = params.Bot(i+1).x.y();
        }
    }
    out["Boudnary"]["Bottom"]["Shape"]["Distance"] = bty_r;
    out["Boudnary"]["Bottom"]["Shape"]["Depth"] = bty_z;
}

void bhc_interface::json_to_boundary(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用

    // 检查 JSON 是否包含 "边界" 键
    if (in.contains("Boudnary")) {
        const auto& boundaryJson = in["Boudnary"];

        // 海面
        if (boundaryJson.contains("Surface")) {
            const auto& seaSurfaceJson = boundaryJson["Surface"];

            // 类型
            std::string seaSurfaceType = seaSurfaceJson["type"].get<std::string>();
            if (seaSurfaceType == "halfspace") {
                this->set_SurfaceLine(seaSurfaceJson["halfspace"]["Depth"].get<double>(),
                                        seaSurfaceJson["halfspace"]["AlphaR"].get<double>(),
                                        seaSurfaceJson["halfspace"]["AlphaI"].get<double>(),
                                        seaSurfaceJson["halfspace"]["BetaR"].get<double>(),
                                        seaSurfaceJson["halfspace"]["BetaI"].get<double>(),
                                        seaSurfaceJson["halfspace"]["Density"].get<double>());
                this->set_surface_Type(BC_Mode::MODE_A_Half_space);
            } else if (seaSurfaceType == "rigid") {
                this->set_surface_Type(BC_Mode::MODE_R_Rigid);
            } else if (seaSurfaceType == "vacuum") {
                this->set_surface_Type(BC_Mode::MODE_V_Vacuum);
            } else if (seaSurfaceType == "file") {
                this->set_surface_Type(BC_Mode::MODE_F_File);
            } else if (seaSurfaceType == "grain") {
                this->set_surface_Type(BC_Mode::MODE_G_Grain);
            } else {
                this->set_surface_Type(BC_Mode::MODE_V_Vacuum); // 默认值
            }

            const auto& atiRArray = seaSurfaceJson["Shape"]["Distance"].get<bhc_json::array_t>();
            const auto& atiZArray = seaSurfaceJson["Shape"]["Depth"].get<bhc_json::array_t>();

            if (atiRArray.size()>0) //非空才设置
            {
                std::vector<Vector2d> atiPts(atiRArray.size());
                for (size_t i = 0; i < atiPts.size(); ++i) {
                    atiPts[i].x() = atiRArray[i].get<double>();
                    atiPts[i].y() = atiZArray[i].get<double>();
                }
                // 参数输入类型
                std::string atiType = seaSurfaceJson["InputType"].get<std::string>();
                if (atiType == "None") {
                    this->set_ATI(atiPts,bdryType_Mode::MODE_NONE);
                } else if (atiType == "Curve") {
                    this->set_ATI(atiPts,bdryType_Mode::MODE_CS_Curve_Short);
                } else if (atiType == "Linear") {
                    this->set_ATI(atiPts,bdryType_Mode::MODE_LS_Curve_Short);
                } else {
                    this->set_ATI(atiPts,bdryType_Mode::MODE_NONE);
                }
            }
            

            
        }


        // 海底
        if (boundaryJson.contains("Bottom")) {
            const auto& seaButtomJson = boundaryJson["Bottom"];
            // 类型
            std::string seaButtonType = seaButtomJson["type"].get<std::string>();
            if (seaButtonType == "halfspace") {
                this->set_BottomLine(seaButtomJson["halfspace"]["Depth"].get<double>(),
                                        seaButtomJson["halfspace"]["AlphaR"].get<double>(),
                                        seaButtomJson["halfspace"]["AlphaI"].get<double>(),
                                        seaButtomJson["halfspace"]["BetaR"].get<double>(),
                                        seaButtomJson["halfspace"]["BetaI"].get<double>(),  
                                        seaButtomJson["halfspace"]["Density"].get<double>());
                this->set_bottom_Type(BC_Mode::MODE_A_Half_space);
            } else if (seaButtonType == "rigid") {
                this->set_bottom_Type(BC_Mode::MODE_R_Rigid);
            } else if (seaButtonType == "vacuum") {
                this->set_bottom_Type(BC_Mode::MODE_V_Vacuum);
            } else if (seaButtonType == "file") {
                this->set_bottom_Type(BC_Mode::MODE_F_File);
            } else if (seaButtonType == "grain") {
                this->set_bottom_Type(BC_Mode::MODE_G_Grain);
            } else {
                this->set_bottom_Type(BC_Mode::MODE_V_Vacuum); // 默认值
            }
            // 读海底地形
            const auto& btyRArray = seaButtomJson["Shape"]["Distance"].get<bhc_json::array_t>();
            const auto& btyZArray = seaButtomJson["Shape"]["Depth"].get<bhc_json::array_t>();
            if(btyRArray.size()>0)
            {
                std::vector<Vector2d> btyPts(btyRArray.size());
                for (size_t i = 0; i < btyPts.size(); ++i) {
                    btyPts[i].x() = btyRArray[i].get<double>();
                    btyPts[i].y() = btyZArray[i].get<double>();
                }
                // 参数输入类型
                std::string btyType = seaButtomJson["InputType"].get<std::string>();
                if (btyType == "None") {
                    this->set_BTY(btyPts,bdryType_Mode::MODE_NONE);
                } else if (btyType == "Curve") {
                    this->set_BTY(btyPts,bdryType_Mode::MODE_CS_Curve_Short);   
                } else if (btyType == "Linear") {
                    this->set_BTY(btyPts,bdryType_Mode::MODE_LS_Curve_Short);
                } else if(btyType == "LinearLong"){
                    const auto& alphaRArray = seaButtomJson["Geo"]["AlphaR"].get<bhc_json::array_t>();
                    const auto& alphaIArray = seaButtomJson["Geo"]["AlphaI"].get<bhc_json::array_t>();
                    const auto& betaRArray  = seaButtomJson["Geo"]["BetaR"].get<bhc_json::array_t>();
                    const auto& betaIArray  = seaButtomJson["Geo"]["BetaI"].get<bhc_json::array_t>();
                    const auto& rhoArray    = seaButtomJson["Geo"]["Density"].get<bhc_json::array_t>();
                    std::vector<HSInfo2> btyHS(btyRArray.size());
                    for (size_t i = 0; i < btyRArray.size(); ++i) 
                    {
                        HSInfo2 hs_tem;
                        hs_tem.alphaR = alphaRArray[i].get<double>();
                        hs_tem.alphaI = alphaIArray[i].get<double>();
                        hs_tem.betaR  = betaRArray[i].get<double>();
                        hs_tem.betaI  = betaIArray[i].get<double>();
                        hs_tem.rho    = rhoArray[i].get<double>();
                        hs_tem.Depth  = btyZArray[i].get<double>();
                        btyHS[i] = hs_tem;
                    }
                    this->set_BTY(btyPts, btyHS, bdryType_Mode::MODE_LL_Curve_Long);
                }
                else{
                    this->set_BTY(btyPts,bdryType_Mode::MODE_NONE);
                }
            }
        }
    }
}



void bhc_interface::BeamType_to_json(bhc_json& out)const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    switch (params.Beam->BeamType.getBeamType())
    {
        case Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian:
            out["BeamType"] = "G";                                      // 几何帽算法
            break;
        case Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian:
            out["BeamType"] = "B";                                      // 高斯帽算法
            break;
        case Beam_Mode::Beam_Type::MODE_S_Gaussian_Simple:              // SGB算法
            out["BeamType"] = "SGB";
            break;
        case Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian:            // 中心射线法
            out["BeamType"] = "C";
            break;
        
    }

    switch(params.Beam->BeamType.getBeamWidthType())
    {
        case Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling:
            out["BeamWidth"] = "Fill";
            break;
        case Beam_Mode::Beam_Width_Type::MODE_M_Minimum_Width:
            out["BeamWidth"] = "Minimum";
            break;
        case Beam_Mode::Beam_Width_Type::MODE_W_WKB:
            out["BeamWidth"] = "WKB";
            break;
        case Beam_Mode::Beam_Width_Type::MODE_None:
            out["BeamWidth"] = "None";
            break;
        case Beam_Mode::Beam_Width_Type::MODE_C_Cerveny:
            out["BeamWidth"] = "Cerveny";
            break;
    }

    switch(params.Beam->BeamType.getBeamCurvatureType())
    {
        case Beam_Mode::Beam_Curvature_Type::MODE_Z_Zero:
            out["CurvatureType"] = "Zero";
            break;
        case Beam_Mode::Beam_Curvature_Type::MODE_S_Single:
            out["CurvatureType"] = "Single";
            break;
        case Beam_Mode::Beam_Curvature_Type::MODE_D_Double:
            out["CurvatureType"] = "Double";
            break;
    }
    switch(params.Beam->BeamType.getBeamShiftType())
    {
        case Beam_Mode::Beam_Shift_Type::MODE_N_None:
            out["BeamShift"] = "None";
            break;
        case Beam_Mode::Beam_Shift_Type::MODE_S_Shift:
            out["BeamShift"] = "Shift";
            break;
    }

    switch(params.Beam->GridType)
    {
        case Grid_Mode::MODE_I_Irregular :
            out["GridType"] = "Irregular";
            break;
        case Grid_Mode::MODE_R_Rectangular :
            out["GridType"] = "Rectangular";
            break;
    }

    switch(params.Beam->SourceType)
    {
        case Source_Mode::MODE_R_Point:
            out["SourceType"] = "Point";
            break;
        case Source_Mode::MODE_X_Line:
            out["SourceType"] = "Line";
            break;
    }
    switch(params.Beam->RunType)
    {
        case Run_Mode::MODE_A_Arrivals:
            out["RunType"] = "Arrivals";
            break;
        case Run_Mode::MODE_C_Coherent_TL :
            out["RunType"] = params.combinedTLReverbOutput
                ? "CoherentReverb" : "Coherent";
            break;
        case Run_Mode::MODE_I_Incoherent_TL :
            out["RunType"] = params.combinedTLReverbOutput
                ? "IncoherentReverb" : "Incoherent";
            break;
        case Run_Mode::MODE_E_EigenRay :
            out["RunType"] = "EigenRay";
            break;
        case Run_Mode::MODE_EA_EigenRay_Arrivals:
            out["RunType"] = "EigenArrivals";
            break;    
        case Run_Mode::MODE_R_Ray :
            out["RunType"] = params.hfmReverbOutput ? "HfmReverb" : params.reverbRayOutput
                ? "ReverbRay"
                : (params.lightweightRayOutput ? "LightRay" : "Ray");
            break;
        case Run_Mode::MODE_S_SemiCoherent_TL :
        out["RunType"] = params.combinedTLReverbOutput
            ? "SemiCoherentReverb" : "SemiCoherent";
            break;
    }

    // 组合 RunType 序列化时明确写出事件 CSV 开关。其他混响声呐参数属于下游
    // RN_models_V2 配置，不在 Bellhop 内部触发最终 RL 计算。
    if (params.combinedTLReverbOutput)
    {
        out["Reverb"]["OutputEventCsv"] = true;
    }
    if (params.hfmReverbOutput) {
        out["HfmEvents"] = {{"IncludeVolume", params.hfmEvents.includeVolume},
            {"VolumeSampleStepM", params.hfmEvents.volumeSampleStepM}, {"OutputEventCsv", params.hfmEvents.outputEventCsv}};
    }

}

void bhc_interface::json_to_BeamType(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用

    // 检查 JSON 是否包含相关键
    if (in.contains("BeamType")) {
        std::string beamType = in["BeamType"].get<std::string>();
        if (beamType == "G") {
            this->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
        } else if (beamType == "B") {
            this->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
        } else if (beamType == "SGB") {
            this->set_BeamType(Beam_Mode::Beam_Type::MODE_S_Gaussian_Simple);
        } else if (beamType == "C") {
            this->set_BeamType(Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian);
        }
    }
    if (in.contains("BeamWidth")) {
        std::string beamWidthType = in["BeamWidth"].get<std::string>();
        if (beamWidthType == "Fill") {
            this->set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling);
        } else if (beamWidthType == "Minimum") {
            this->set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_M_Minimum_Width);
        } else if (beamWidthType == "WKB") {
            this->set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_W_WKB);
        } else if (beamWidthType == "None") {
            this->set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_None);
        } else if (beamWidthType == "Cerveny") {
            this->set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_C_Cerveny);
        }
    }

    if (in.contains("CurvatureType")) {
        std::string beamCurvatureType = in["CurvatureType"].get<std::string>();
        if (beamCurvatureType == "Zero") {
            this->set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_Z_Zero);
        } else if (beamCurvatureType == "Single") {
            this->set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_S_Single);
        } else if (beamCurvatureType == "Double") {
            this->set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_D_Double);
        }
    }

    if (in.contains("BeamShift")) {
        std::string beamShiftType = in["BeamShift"].get<std::string>();
        if (beamShiftType == "None") {
            this->set_BeamShiftType(Beam_Mode::Beam_Shift_Type::MODE_N_None);
        } else if (beamShiftType == "Shift") {
            this->set_BeamShiftType(Beam_Mode::Beam_Shift_Type::MODE_S_Shift);
        }
    }

    if (in.contains("GridType")) {
        std::string gridType = in["GridType"].get<std::string>();
        if (gridType == "Irregular") {
            this->set_GridType(Grid_Mode::MODE_I_Irregular);
        } else if (gridType == "Rectangular") {
            this->set_GridType(Grid_Mode::MODE_R_Rectangular);
        }
    }

    if (in.contains("SourceType")) {
        std::string sourceType = in["SourceType"].get<std::string>();
        if (sourceType == "Point") {
            this->set_SourceType(Source_Mode::MODE_R_Point);
        } else if (sourceType == "Line") {
            this->set_SourceType(Source_Mode::MODE_X_Line);
        }
    }

    if (in.contains("RunType")) {
        std::string runType = in["RunType"].get<std::string>();
        params.reverbRayOutput = false;
        // [相对10.06] 每次解析先清空HFM专用状态，避免复用接口切换回普通TL时残留体事件采样。
        params.hfmReverbOutput = false;
        params.hfmEvents = HfmEventOptions{};
        params.lightweightRayOutput = false;
        params.combinedTLReverbOutput = false;
        params.rayStorageMaxPointsPerRay = MaxN;
        params.reverbCompute.enableWithTL = false;
        params.reverbOutput.enableTLEventCsv = false;
        if (runType == "Arrivals") 
        {
            this->set_RunMode(Run_Mode::MODE_A_Arrivals);
        } 
        else if (runType == "Coherent") 
        {
            this->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        } 
        else if (runType == "Incoherent") 
        {
            this->set_RunMode(Run_Mode::MODE_I_Incoherent_TL);
        } 
        else if (runType == "EigenRay") 
        {
            this->set_RunMode(Run_Mode::MODE_E_EigenRay);
        }
        else if (runType == "EigenArrivals" ||runType == "EigenRayArrivals" ||runType == "ArrivalsEigenRay")
        {
            this->set_RunMode(Run_Mode::MODE_EA_EigenRay_Arrivals);
        }
        else if (runType == "Ray") 
        {
            this->set_RunMode(Run_Mode::MODE_R_Ray);
        }
        else if (runType == "ReverbRay")
        {
            params.reverbRayOutput = true;
            this->set_RunMode(Run_Mode::MODE_R_Ray);
        }
        // [相对10.06] 新模式仅追踪中心频率的声线；事件在内存中交给HFM后处理，不生成最终RL。
        else if (runType == "HfmReverb" || runType == "HFMReverb")
        {
            this->set_RunMode(Run_Mode::MODE_R_Ray);
            params.hfmReverbOutput = true;
            params.rayStorageMaxPointsPerRay = 512; // 事件已从完整轨迹提取，最终轨迹缓存可缩减
            if (in.contains("HfmEvents")) {
                const auto &options = in.at("HfmEvents");
                params.hfmEvents.includeVolume = options.value("IncludeVolume", true);
                params.hfmEvents.volumeSampleStepM = options.value("VolumeSampleStepM", 25.0);
                params.hfmEvents.outputEventCsv = options.value("OutputEventCsv", false);
            }
        }
        else if (runType == "LightRay" || runType == "LightweightRay")
        {
            params.lightweightRayOutput = true;
            params.rayStorageMaxPointsPerRay = 512;
            this->set_RunMode(Run_Mode::MODE_R_Ray);
        }
        else if (runType == "SemiCoherent")
        {
            this->set_RunMode(Run_Mode::MODE_S_SemiCoherent_TL);
        }
        // 三个组合业务名继续映射到原 C/I/S 数值内核，只额外打开 TL 事件采集
        // 和 CSV 输出，因此原传播损失公式与结果格式均不改变。
        else if (runType == "CoherentReverb" ||
                 runType == "IncoherentReverb" ||
                 runType == "SemiCoherentReverb")
        {
            params.combinedTLReverbOutput = true;
            params.reverbCompute.enableWithTL = true;
            params.reverbOutput.enableTLEventCsv = true;
            if (runType == "CoherentReverb")
            {
                this->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
            }
            else if (runType == "IncoherentReverb")
            {
                this->set_RunMode(Run_Mode::MODE_I_Incoherent_TL);
            }
            else
            {
                this->set_RunMode(Run_Mode::MODE_S_SemiCoherent_TL);
            }
        }
    }

}


//反射系数
void bhc_interface::refl_to_json( bhc_json& out)const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    //顶部
    bhc_json top_refl_R = bhc_json::array();
    bhc_json top_refl_theta = bhc_json::array();
    bhc_json top_refl_phi = bhc_json::array();
    
    if(params.ReflectionCoef.RTop.size() > 1)
    {
        for(size_t i=0;i<params.ReflectionCoef.RTop.size();i++)
        {
            top_refl_R[i] = params.ReflectionCoef.RTop(i).R;
            top_refl_theta[i] = params.ReflectionCoef.RTop(i).theta;
            top_refl_phi[i] = params.ReflectionCoef.RTop(i).phi*RadDeg;
        }
    }
    
    out["ReflCoef"]["Surface"]["R"] = top_refl_R;
    out["ReflCoef"]["Surface"]["theta"] = top_refl_theta;
    out["ReflCoef"]["Surface"]["phi"] = top_refl_phi;

    //底部
    bhc_json bot_refl_R = bhc_json::array();
    bhc_json bot_refl_theta = bhc_json::array();
    bhc_json bot_refl_phi = bhc_json::array();

    if(params.ReflectionCoef.RBot.size() > 1)
    {
        for(size_t i=0;i<params.ReflectionCoef.RBot.size();i++)
        {
            bot_refl_R[i] = params.ReflectionCoef.RBot(i).R;
            bot_refl_theta[i] = params.ReflectionCoef.RBot(i).theta;
            bot_refl_phi[i] = params.ReflectionCoef.RBot(i).phi;
        }
    }
    
    out["ReflCoef"]["Bottom"]["R"] = bot_refl_R;
    out["ReflCoef"]["Bottom"]["theta"] = bot_refl_theta;
    out["ReflCoef"]["Bottom"]["phi"] = bot_refl_phi;
    
}

void bhc_interface::json_to_refl(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用

    // 检查 JSON 是否包含 "反射系数" 键
    if (in.contains("ReflCoef")) {
        const auto& reflJson = in["ReflCoef"];

        // 处理海面反射系数
        if (reflJson.contains("Surface")) {
            const auto& seaSurfaceJson = reflJson["Surface"];

            // 获取幅度、角度和相位数组
            const auto& topReflRArray = seaSurfaceJson["R"].get<bhc_json::array_t>();
            const auto& topReflThetaArray = seaSurfaceJson["theta"].get<bhc_json::array_t>();
            const auto& topReflPhiArray = seaSurfaceJson["phi"].get<bhc_json::array_t>();

            // 设置 RTop 的大小并填充数据
            if (topReflRArray.size()>0)
            {
                std::vector<ReflectionCoef> topRefl(topReflRArray.size());
                for (size_t i = 0; i < topReflRArray.size(); ++i) {
                    topRefl[i].R = topReflRArray[i].get<double>();
                    topRefl[i].theta = topReflThetaArray[i].get<double>();
                    topRefl[i].phi = topReflPhiArray[i].get<double>(); // 将相位从度转换为弧度
                }
                this->set_ReflCoef_Top(topRefl);
            }

        }

        // 处理海底反射系数
        if (reflJson.contains("Bottom")) {
            const auto& seaBottomJson = reflJson["Bottom"];

            // 获取幅度、角度和相位数组
            const auto& botReflRArray = seaBottomJson["R"].get<bhc_json::array_t>();
            const auto& botReflThetaArray = seaBottomJson["theta"].get<bhc_json::array_t>();
            const auto& botReflPhiArray = seaBottomJson["phi"].get<bhc_json::array_t>();

            if(botReflRArray.size() > 0)
            {
                std::vector<ReflectionCoef> botRefl(botReflRArray.size());
                for (size_t i = 0; i < botReflRArray.size(); ++i) {
                    botRefl[i].R = botReflRArray[i].get<double>();
                    botRefl[i].theta = botReflThetaArray[i].get<double>();
                    botRefl[i].phi = botReflPhiArray[i].get<double>(); // 相位保持原样
                }
                this->set_ReflCoef_Bottom(botRefl);
            }
            
        }
    }
}
        
    


void bhc_interface::SBP_to_json(bhc_json& out)const
{
    auto &params = this->getParams_const(); //获取参数的常量引用
    //设置SBP
    bhc_json SBP_pat,SBP_theta;
    for(size_t i=0;i<params.SBP->NSBPPts;i++)
    {
        SBP_pat[i] = params.SBP->pat(i);
        SBP_theta[i] = params.SBP->theta(i);
    }
    out["SBP"]["pat"] = SBP_pat;
    out["SBP"]["theta"] = SBP_theta;

}

void bhc_interface::json_to_SBP(const bhc_json& in)
{
    auto &params = this->getParams(); // 获取参数的非常量引用

    // 检查 JSON 是否包含 "指向性" 键
    if (in.contains("SBP")) {
        const auto& sbpJson = in["SBP"];

        // 获取角度和幅度数组
        const auto& sbpThetaArray = sbpJson["theta"].get<bhc_json::array_t>();
        const auto& sbpPatArray = sbpJson["pat"].get<bhc_json::array_t>();

        // 确保角度和幅度数组长度一致
        if (sbpThetaArray.size() != sbpPatArray.size()) {
            throw std::runtime_error("角度和幅度数组长度不匹配");
        }

        VectorXd theta(sbpThetaArray.size());
        VectorXd pat(sbpPatArray.size());
        // 填充角度和幅度数据
        for (size_t i = 0; i < sbpThetaArray.size(); ++i) {
            theta(i) = sbpThetaArray[i].get<double>();
            pat(i) = sbpPatArray[i].get<double>();
        }
        this->set_SBP(pat,theta);
    }
}

void bhc_interface::json_to_tx_vertical_array(const bhc_json &in)
{
    if (!in.contains("TxVerticalArray"))
    {
        return;
    }

    const auto &arrayJson = in["TxVerticalArray"];
    TxVerticalArrayConfig config;
    config.enable = arrayJson.value("Enable", false);
    config.centerDepth = arrayJson.value("CenterDepth", 0.0);
    config.elementSpacing = arrayJson.value("ElementSpacing", 0.0);
    config.elementCount = arrayJson.value("ElementCount", 0);
    config.steerAngleDeg = arrayJson.value("SteerAngleDeg", 0.0);
    config.normalizePower = arrayJson.value("NormalizePower", true);
    config.amplitudeWindow =
        arrayJson.value("AmplitudeWindow", std::string("Uniform"));
    config.phaseSign = arrayJson.value("PhaseSign", -1);

    if (arrayJson.contains("ElementDepths"))
    {
        config.elementDepths =
            arrayJson["ElementDepths"].get<std::vector<double>>();
    }

    this->set_TxVerticalArray(config);
}

void bhc_interface::tx_vertical_array_to_json(bhc_json &out) const
{
    const auto &config = this->getParams_const().txVerticalArray;
    out["TxVerticalArray"]["Enable"] = config.enable;
    if (!config.enable)
    {
        return;
    }

    out["TxVerticalArray"]["ElementDepths"] = config.elementDepths;
    out["TxVerticalArray"]["CenterDepth"] = config.centerDepth;
    out["TxVerticalArray"]["ElementSpacing"] = config.elementSpacing;
    out["TxVerticalArray"]["ElementCount"] = config.elementCount;
    out["TxVerticalArray"]["SteerAngleDeg"] = config.steerAngleDeg;
    out["TxVerticalArray"]["NormalizePower"] = config.normalizePower;
    out["TxVerticalArray"]["AmplitudeWindow"] = config.amplitudeWindow;
    out["TxVerticalArray"]["PhaseSign"] = config.phaseSign;
}

/**
 * 从 JSON 读取真空海面粗糙度损失参数。
 *
 * RoughSurfaceLoss 缺失时显式恢复为默认关闭，以保证旧 JSON 的计算行为不变。
 * RmsSurfaceHeightM 表示 RMS 浪高，单位为 m；开启且数值为 0 时损失因子为 1。
 */
void bhc_interface::json_to_rough_surface_loss(const bhc_json &in)
{
    RoughSurfaceLossConfig config;
    if (in.contains("RoughSurfaceLoss"))
    {
        const auto &lossJson = in["RoughSurfaceLoss"];
        config.enable = lossJson.value("Enable", false);
        config.rmsSurfaceHeight = lossJson.value("RmsSurfaceHeightM", 0.0);
    }

    if (!std::isfinite(config.rmsSurfaceHeight) || config.rmsSurfaceHeight < 0.0)
    {
        throw std::invalid_argument(
            "RoughSurfaceLoss.RmsSurfaceHeightM must be finite and >= 0");
    }
    this->getParams().roughSurfaceLoss = config;
}

/** 将当前真空海面粗糙度损失配置写回 JSON。 */
void bhc_interface::rough_surface_loss_to_json(bhc_json &out) const
{
    const auto &config = this->getParams_const().roughSurfaceLoss;
    out["RoughSurfaceLoss"]["Enable"] = config.enable;
    out["RoughSurfaceLoss"]["RmsSurfaceHeightM"] = config.rmsSurfaceHeight;
}



















#endif //BELLHOPLY_JSON_IN_OUT_HPP
