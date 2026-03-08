#include "paramsBase.h"
class input_Angles: public paramsBase {
public:
    input_Angles(){}
    virtual ~input_Angles(){}

    virtual void Init(parameters &params) const override {}

    virtual void Default(parameters &params) const override
    {
        auto &angles = params.Angles;
        angles->isDeg = false; //默认角度单位为度
        //估计角度数量
        EstimateNumAngles(params);

        angles->alpha.resize(angles->Nalpha);
        for (int jj = 0; jj < angles->Nalpha; ++jj)
        {
            angles->alpha[jj] = (float)(jj*360/(float)(angles->Nalpha));
        }
        angles->is_Linspace = true; //默认角度间距为线性
        //std::cout<<"input_Angles::Default() is called!"<<std::endl;
    }


    virtual void Preprocess(parameters &params) const override
    {
        auto &angles = params.Angles;
        
        if(!angles->isDeg)
        {
            //将角度单位转化为弧度
            for (int i =0;i<angles->Nalpha;i++)
            {
                angles->alpha[i] *= DegRad;
            }
            angles->isDeg = true;
        }

        
        //设置角度间距
        angles->Dalpha = 0.0;
        if(angles->Dalpha != 1)
        {
            angles->Dalpha = (angles->alpha[angles->Nalpha-1] - angles->alpha[0])/(angles->Nalpha-1);
        }
        //std::cout<<"input_Angles::Preprocess() is called!"<<std::endl;
    }

    //设置角度
    void set_angles(parameters &params, const VectorXd &angles_in)
    {
        auto &angles = params.Angles;
        angles->Nalpha = angles_in.size();
        angles->alpha.resize(angles->Nalpha);
        angles->alpha = angles_in;
        angles->is_Linspace = false; //默认角度间距为线性
    }

    void set_angles(parameters &params, const double &start, const double &end, const int &Nalpha)
    {   
        auto &angles = params.Angles;

        if(Nalpha == 0)
        {
            EstimateNumAngles(params);
        }
        else
        {
            angles->Nalpha = Nalpha;
        }


        angles->alpha.resize(angles->Nalpha);
        linspace(start,end,angles->Nalpha,angles->alpha); // 角度插值

        Sort(angles->alpha, angles->Nalpha); // 排序
        angles->is_Linspace = true; //默认角度间距为线性
    }

    //获取角度
    VectorXd get_angles(const parameters &params) const
    {
        auto &angles = params.Angles;
        return angles->isDeg ? (angles->alpha * RadDeg) : angles->alpha;
    }



    private:
    //估计角度数量
    void EstimateNumAngles(parameters &params)const
    {
        auto &angles = params.Angles;

        if (params.Beam->RunType ==  Run_Mode::MODE_R_Ray)
        {
            angles->Nalpha = 50;
        }
        else
        {   
            // 防御性检查：确保位置参数已正确初始化
            if (params.Pos->NRr <= 0 || params.Pos->Rr.size() <= 0) {
                angles->Nalpha = 300;  // 使用默认值
                return;
            }
            
            constexpr float c0 = 1500.0;
            angles->Nalpha = std::max(int(0.03*params.Pos->Rr(params.Pos->NRr - 1)*params.freqinfo->freq/c0),300);
            double d_theta_recommended = atan(params.Bdry->Bot.HS.Depth /(10.0*params.Pos->Rr(params.Pos->NRr - 1)));
            angles->Nalpha = std::max(angles->Nalpha,static_cast<int>(pi/d_theta_recommended));
        }

    }




};