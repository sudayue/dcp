#include "paramsBase.h"


class input_Beam : public paramsBase {
public:
input_Beam() {}
    virtual ~input_Beam() {}
    virtual void Init(parameters &params) const override {}
    virtual void Default(parameters &params) const override
    {
        auto &Beam = params.Beam;

        Beam->BeamType.setBeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian); // 笛卡尔坐标系
        Beam->BeamType.setBeamShiftType(Beam_Mode::Beam_Shift_Type::MODE_N_None); // 无位移
        Beam->BeamType.setBeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_S_Single);// 单倍
        Beam->BeamType.setBeamWidthType(Beam_Mode::Beam_Width_Type::MODE_M_Minimum_Width);// Cerveny宽度控制



        Beam->deltas = float(0.0);
        Beam->Box.z = Beam->Box.r = float(-1.0);

        Beam->epsMultiplier = float(1.0);
        Beam->rLoop         = float(100.0);   
        Beam->Nimage        = 3;
        Beam->iBeamWindow   = 5;
        Beam->Component     = ' ';

        Beam->Box.z = float(6000.0);
        Beam->Box.r = float(101.0);
        Beam->is_km = false;
        //std::cout<<"input_Beam::Default() is called!"<<std::endl;
    }

    virtual void Preprocess(parameters &params) const override
    {
        auto &Beam = params.Beam;

        // Automatic step size selection
        if(std::abs(Beam->deltas - float(0.0))< 1e-6) {
            // Beam->deltas = (params.Bdry->Bot.HS.Depth - params.Bdry->Top.HS.Depth)
            //     / float(10.0);
               Beam->deltas = (params.Pos->Rz(params.Pos->NRz-1)- params.Bdry->Top.HS.Depth)
                   / float(10.0); // 这里步长做了修改
            Beam->autoDeltas = true;
        }
        if(!Beam->is_km) 
        {
            Beam->Box.r *= 1000; // km to m
            Beam->is_km = true;
        }

        //std::cout<<"input_Beam::Preprocess() is called!"<<std::endl;
    }
    //设置射线类型
    void setBeamType(parameters &params, Beam_Mode::Beam_Type type) {
        auto &Beam = params.Beam;
        Beam->BeamType.setBeamType(type);
    }
    //设置位移类型
    void setBeamShiftType(parameters &params, Beam_Mode::Beam_Shift_Type type) {
        auto &Beam = params.Beam;
        Beam->BeamType.setBeamShiftType(type);
    }
    //设置曲率类型
    void setBeamCurvatureType(parameters &params, Beam_Mode::Beam_Curvature_Type type) {
        auto &Beam = params.Beam;
        Beam->BeamType.setBeamCurvatureType(type);
    }
    //设置宽度类型
    void setBeamWidthType(parameters &params, Beam_Mode::Beam_Width_Type type) {
        auto &Beam = params.Beam;
        Beam->BeamType.setBeamWidthType(type);
    }
    //设置网格类型
    void setGridType(parameters &params, Grid_Mode type) {
        auto &Beam = params.Beam;
        Beam->GridType = type;
    }


    //设置声场范围
    void setBox(parameters &params, float r, float z) {
        auto &Beam = params.Beam;
        Beam->Box.r = r;
        Beam->Box.z = z;
    }
    //设置步长
    void setDeltas(parameters &params, float deltas) {
        auto &Beam = params.Beam;
        Beam->deltas = deltas;
    }
    //设置偏转角
    void setEpsMultiplier_rLoop(parameters &params, float epsMultiplier, float rLoop) {
        auto &Beam = params.Beam;
        Beam->epsMultiplier = epsMultiplier;
        Beam->rLoop = rLoop;
    }
    //设置图像数目和窗口大小
    void setNimage_iBeamWindow_Component(parameters &params, int Nimage, int iBeamWindow, char Component) {
        auto &Beam = params.Beam;
        Beam->Nimage = Nimage;
        Beam->iBeamWindow = iBeamWindow;
        Beam->Component = Component;
    }

    //设置运行模式
    void setRunMode(parameters &params, Run_Mode mode) {
        auto &Beam = params.Beam;
        Beam->RunType = mode;
    }
    //设置声源类型
    void setSourceType(parameters &params, Source_Mode type) {
        auto &Beam = params.Beam;
        Beam->SourceType = type;
    }

    BeamStructure get_BeamStructure(const parameters &params) const {
        BeamStructure beam;
        beam.NBeams = params.Beam->NBeams;
        beam.Nimage = params.Beam->Nimage;
        beam.iBeamWindow = params.Beam->iBeamWindow;
        beam.deltas = params.Beam->deltas;
        beam.epsMultiplier = params.Beam->epsMultiplier;
        beam.rLoop = params.Beam->rLoop;
        beam.Component = params.Beam->Component;
        beam.BeamType = params.Beam->BeamType;
        beam.RunType = params.Beam->RunType;
        beam.SourceType = params.Beam->SourceType;
        beam.GridType = params.Beam->GridType;
        beam.Box = params.Beam->Box;
        beam.autoDeltas = params.Beam->autoDeltas;
        beam.is_km = params.Beam->is_km;
        return beam;
    }





private:


};