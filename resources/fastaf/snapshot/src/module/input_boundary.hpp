#include "paramsBase.h"
//描述地形的
class input_Boundary : public paramsBase {
public:
    input_Boundary() {}
    virtual ~input_Boundary() {}

    virtual void Init(parameters &params) const override {
        params.NatiPts = 2;// @brief 顶部边界点数
        params.NbtyPts = 2; // @brief 底部边界点数
        params.ft = float(1.0e20);
    }
    
    virtual void Default(parameters &params) const override
    {   
        params.atiType = bdryType_Mode::MODE_NONE; // @brief 顶部边界类型
        params.btyType = bdryType_Mode::MODE_NONE; // @brief 底部边界类型

        params.Bdry->Bot.HS.BC = BC_Mode::MODE_V_Vacuum; // @brief 底部边界条件 默认真空
        params.Bdry->Top.HS.BC = BC_Mode::MODE_V_Vacuum; // @brief 顶部边界条件 默认真空


        //默认没有设置
        params.isBotSet = false;
        params.isTopSet = false;

        //std::cout<<"input_Boundary::Default() is called"<<std::endl;
    }

    virtual void Preprocess(parameters &params) const override
    {   
        if(!params.isBotSet) Default_Bot(params);
        if(!params.isTopSet) Default_Top(params);


        // constexpr double betaPowerLaw = 1.0;
        ComputeBdryTangentNormal(params);
        //对BC也要进行处理
        auto &HS = params.Bdry->Top.HS;
        switch (HS.BC)
        {
        case BC_Mode::MODE_A_Half_space :
                //计算cP和cS
                HS.cP = CRCI(HS.Depth,
                    HS.alphaR,
                    HS.alphaI,
                    params.freqinfo->freq,
                    params.freqinfo->freq,
                    params.AttenUnit,
                    params.ft);
                
                HS.cS = CRCI(HS.Depth,
                    HS.betaR,
                    HS.betaI,
                    params.freqinfo->freq,
                    params.freqinfo->freq,
                    params.AttenUnit,
                    params.ft);
                
                
            break;
        
        case BC_Mode::MODE_G_Grain:
            double vr, rhor, alpha2_f;
            double &Mz = HS.Mz;
            if (Mz >= -1 && Mz < 1)
            {
                vr = 0.002709 * pow(Mz, 2) - 0.056452 * Mz + 1.2778;
                rhor = 0.007797 * pow(Mz, 2) - 0.17057 * Mz + 2.3139;
            }
            else if (Mz >= 1 && Mz < 5.3)
            {
                vr = -0.0014881 * pow(Mz, 3) + 0.0213937 * pow(Mz, 2) - 0.1382798 * Mz + 1.3425;
                rhor = -0.0165406 * pow(Mz, 3) + 0.2290201 * pow(Mz, 2) - 1.1069031 * Mz + 3.0455;
            }
            else
            {
                vr = -0.0024324 * Mz + 1.0019;
                rhor = -0.0012973 * Mz + 1.1565;
            }

            if (Mz >= -1 && Mz < 0)
            {
                alpha2_f = 0.4556;
            }
            else if (Mz >= 0 && Mz < 2.6)
            {
                alpha2_f = 0.4556 + 0.0245 * Mz;
            }
            else if (Mz >= 2.6 && Mz < 4.5)
            {
                alpha2_f = 0.1978 + 0.1245 * Mz;
            }
            else if (Mz >= 4.5 && Mz < 6.0)
            {
                alpha2_f = 8.0399 - 2.5228 * Mz + 0.20098 * pow(Mz, 2);
            }
            else if (Mz >= 6.0 && Mz < 9.5)
            {
                alpha2_f = 0.9431 - 0.2041 * Mz + 0.0117 * pow(Mz, 2);
            }
            else
            {
                alpha2_f = 0.0601;
            }
            double alphaR = vr * 1500.0;
            double alphaI = alpha2_f * (vr / 1000) * 1500.0 * log(10.0) / (40.0 * pi); // loss parameter Sect. IV., Eq. (4) of handbook
            HS.cP = CRCI(HS.Depth,
                alphaR,
                alphaI,
                params.freqinfo->freq,
                params.freqinfo->freq,
                params.AttenUnit,
                params.ft);
            
            HS.cS = 0.0;
            HS.rho = rhor;
            break;

        }

        auto &HS1 = params.Bdry->Bot.HS;
        switch (HS1.BC)
        {
        case BC_Mode::MODE_A_Half_space :
                //计算cP和cS
                HS1.cP = CRCI(HS1.Depth,
                    HS1.alphaR,
                    HS1.alphaI,
                    params.freqinfo->freq,
                    params.freqinfo->freq,
                    params.AttenUnit,
                    params.ft);
                
                HS1.cS = CRCI(HS1.Depth,
                    HS1.betaR,
                    HS1.betaI,
                    params.freqinfo->freq,
                    params.freqinfo->freq,
                    params.AttenUnit,
                    params.ft);
                
                
            break;
        
        case BC_Mode::MODE_G_Grain:
            double vr, rhor, alpha2_f;
            double &Mz = HS1.Mz;
            if (Mz >= -1 && Mz < 1)
            {
                vr = 0.002709 * pow(Mz, 2) - 0.056452 * Mz + 1.2778;
                rhor = 0.007797 * pow(Mz, 2) - 0.17057 * Mz + 2.3139;
            }
            else if (Mz >= 1 && Mz < 5.3)
            {
                vr = -0.0014881 * pow(Mz, 3) + 0.0213937 * pow(Mz, 2) - 0.1382798 * Mz + 1.3425;
                rhor = -0.0165406 * pow(Mz, 3) + 0.2290201 * pow(Mz, 2) - 1.1069031 * Mz + 3.0455;
            }
            else
            {
                vr = -0.0024324 * Mz + 1.0019;
                rhor = -0.0012973 * Mz + 1.1565;
            }

            if (Mz >= -1 && Mz < 0)
            {
                alpha2_f = 0.4556;
            }
            else if (Mz >= 0 && Mz < 2.6)
            {
                alpha2_f = 0.4556 + 0.0245 * Mz;
            }
            else if (Mz >= 2.6 && Mz < 4.5)
            {
                alpha2_f = 0.1978 + 0.1245 * Mz;
            }
            else if (Mz >= 4.5 && Mz < 6.0)
            {
                alpha2_f = 8.0399 - 2.5228 * Mz + 0.20098 * pow(Mz, 2);
            }
            else if (Mz >= 6.0 && Mz < 9.5)
            {
                alpha2_f = 0.9431 - 0.2041 * Mz + 0.0117 * pow(Mz, 2);
            }
            else
            {
                alpha2_f = 0.0601;
            }
            double alphaR = vr * 1500.0;
            double alphaI = alpha2_f * (vr / 1000) * 1500.0 * log(10.0) / (40.0 * pi); // loss parameter Sect. IV., Eq. (4) of handbook
            HS1.cP = CRCI(HS.Depth,
                alphaR,
                alphaI,
                params.freqinfo->freq,
                params.freqinfo->freq,
                params.AttenUnit,
                params.ft);
            
            HS1.cS = 0.0;
            HS1.rho = rhor;
            break;

        }


        //std::cout<<"input_Boundary::Preprocess() is called"<<std::endl;
    }

    //顶部边界类型选项
    void set_surface_Type(parameters &params,BC_Mode bc)
    {
        params.Bdry->Top.HS.BC = bc;
    }
    //底部边界类型选项
    void set_bottom_Type(parameters &params,BC_Mode bc)
    {
        params.Bdry->Bot.HS.BC = bc;
    }


    // 设置海面，只有点的坐标，没有其他信息
    void setATI(parameters &params, const std::vector<Vector2d> &atiPts, const bdryType_Mode &atiType)
    {
        auto &top = params.Top; // 顶部边界
        params.atiType = atiType;//边界类型赋值
        params.NatiPts = atiPts.size()+2; // @brief 顶部边界点数
        top.resize(1,atiPts.size()+2);
        //入参
        for(int i=0;i<atiPts.size();i++){
            top(i+1).x = atiPts[i];
        }
        //确定无限远边界
        top(0).x.x() = -HUGE1;
        top(0).x.y() = atiPts[0].y();

        top(params.NatiPts-1).x.x() = HUGE1;
        top(params.NatiPts-1).x.y() = atiPts[atiPts.size()-1].y();
        //check
        params.isTopSet = true;
    }
    // 设置海面，只有点的坐标，带HS信息
    void setATI(parameters &params, const std::vector<Vector2d> &atiPts, const std::vector<HSInfo2> &atiHS,const bdryType_Mode &atiType)
    {
        auto &top = params.Top; // 顶部边界
        params.atiType = atiType;//边界类型赋值
        params.NatiPts = atiPts.size()+2; // @brief 顶部边界点数
        top.resize(1,atiPts.size()+2);
        //入参
        for(int i=0;i<atiPts.size();i++){
            top(i+1).x = atiPts[i];
            top(i+1).HS = atiHS[i];
        }
        //确定无限远边界
        top(0).x.x() = -HUGE1;
        top(0).x.y() = atiPts[0].y();

        top(params.NatiPts-1).x.x() = HUGE1;
        top(params.NatiPts-1).x.y() = atiPts[atiPts.size()-1].y();
        //check
        params.isTopSet = true;
    }

    // 设置海面，只有点的坐标，没有其他信息
    void setBTY(parameters &params, const std::vector<Vector2d> &btyPts, const bdryType_Mode &btyType)
    {
        auto &bot = params.Bot; // 底部边界
        params.btyType = btyType;//边界类型赋值
        params.NbtyPts = btyPts.size() + 2; // @brief 底部边界点数
        bot.resize(1,btyPts.size() + 2);
        //入参

        for(int i=0;i<btyPts.size();i++){
            bot(i+1).x = btyPts[i];
        }
        //确定无限远边界
        bot(0).x.x() = -HUGE1;
        bot(0).x.y() = btyPts[0].y();

        bot(params.NbtyPts-1).x.x() = HUGE1;
        bot(params.NbtyPts-1).x.y() = btyPts[btyPts.size()-1].y();
        //check
        params.isBotSet = true;

    }
    // 设置海底，只有点的坐标，带HS信息，长输入
    void setBTY(parameters &params, const std::vector<Vector2d> &btyPts, const std::vector<HSInfo2> &btyHS, const bdryType_Mode &btyType)
    {
        auto &bot = params.Bot; // 底部边界
        params.btyType = btyType;//边界类型赋值
        params.NbtyPts = btyPts.size()+2; // @brief 底部边界点数
        bot.resize(1,btyPts.size()+2);
        //入参
        for(int i=0;i<btyPts.size();i++){
            HSInfo2 hs = btyHS[i];   
            hs.cP = CRCI(hs.Depth,
                    hs.alphaR,
                    hs.alphaI,
                    params.freqinfo->freq,
                    params.freqinfo->freq,
                    params.AttenUnit,
                    params.ft);
            hs.cS = CRCI(hs.Depth,
                    hs.betaR,
                    hs.betaI,
                    params.freqinfo->freq,
                    params.freqinfo->freq,
                    params.AttenUnit,
                    params.ft);
            bot(i+1).x = btyPts[i];
            bot(i+1).HS = hs;
        }
        //确定无限远边界
        bot(0).x.x() = -HUGE1;
        bot(0).x.y() = btyPts[0].y();
        bot(0).HS = bot(1).HS; // 将第一个点的值赋给保护点
        bot(params.NbtyPts-1).x.x() = HUGE1;
        bot(params.NbtyPts-1).x.y() = btyPts[btyPts.size()-1].y();
        bot(params.NbtyPts-1).HS = bot(params.NbtyPts-2).HS; // 将最后一个点的HS信息赋给无限远边界点
        //check
        params.isBotSet = true;
    }

    // 设置海底半空间
    void setBottomLine(parameters &params,double zTemp,double alphaR,double alphaI,double betaR,double betaI,double rho)
    {
        auto &hs = params.Bdry->Bot.HS;
        hs.Depth = zTemp;
        hs.alphaR = alphaR;
        hs.alphaI = alphaI;
        hs.betaR = betaR;
        hs.betaI = betaI;
        hs.rho = rho;
        params.ft = 1000.0;

        hs.BC = BC_Mode::MODE_A_Half_space;
    }
    //设置海面半空间
    void setSurfaceLine(parameters &params,double zTemp,double alphaR,double alphaI,double betaR,double betaI,double rho)
    {
        auto &hs = params.Bdry->Top.HS;
        hs.Depth = zTemp;
        hs.alphaR = alphaR;
        hs.alphaI = alphaI;
        hs.betaR = betaR;
        hs.betaI = betaI;
        hs.rho = rho;
        
        hs.BC = BC_Mode::MODE_A_Half_space;
    }
    //设置粒子边界条件
    void setSurface_Grain(parameters &params,double zTemp,double Mz)
    {
        auto &hs = params.Bdry->Top.HS;
        hs.Depth = zTemp;
        hs.Mz = Mz;
        hs.BC = BC_Mode::MODE_G_Grain;
        
    }
    //设置粒子边界条件
    void setBottom_Grain(parameters &params,double zTemp,double Mz)
    {
        auto &hs = params.Bdry->Bot.HS;
        hs.Depth = zTemp;
        hs.Mz = Mz;
        hs.BC = BC_Mode::MODE_G_Grain;
    }

    //get
    BC_Mode get_surface_Type(parameters &params)
    {
        return params.Bdry->Top.HS.BC;
    }

    BC_Mode get_bottom_Type(parameters &params)
    {
        return params.Bdry->Bot.HS.BC;
    }
    
    std::vector<Vector2d> get_ATI(const parameters &params)
    {
        std::vector<Vector2d> atiPts(params.NatiPts-2);
        if(params.NatiPts !=2)
        {
            for(size_t i=0;i<params.NatiPts-1;i++)
            {     
                atiPts[i].x() = params.Top(i+1).x.x();
                atiPts[i].y() = params.Top(i+1).x.y();
            }
        }
        return atiPts;
    }

    std::vector<Vector2d> get_BTY(const parameters &params)
    {
        std::vector<Vector2d> btyPts(params.NbtyPts-2);
        if(params.NbtyPts !=2)
        {
            for(size_t i=0;i<params.NbtyPts-1;i++)
            {     
                btyPts[i].x() = params.Bot(i+1).x.x();
                btyPts[i].y() = params.Bot(i+1).x.y();
            }

        }
        return btyPts;
    }

    VectorXd get_BottomLine(const parameters &params)
    {
        VectorXd bottomLine(6);
        bottomLine(0) = params.Bdry->Bot.HS.Depth;
        bottomLine(1) = params.Bdry->Bot.HS.alphaR;
        bottomLine(2) = params.Bdry->Bot.HS.alphaI;
        bottomLine(3) = params.Bdry->Bot.HS.betaR;
        bottomLine(4) = params.Bdry->Bot.HS.betaI;
        bottomLine(5) = params.Bdry->Bot.HS.rho;
        return bottomLine;
    }

    VectorXd get_SurfaceLine(const parameters &params)
    {
        VectorXd surfaceLine(6);
        surfaceLine(0) = params.Bdry->Top.HS.Depth;
        surfaceLine(1) = params.Bdry->Top.HS.alphaR;
        surfaceLine(2) = params.Bdry->Top.HS.alphaI;
        surfaceLine(3) = params.Bdry->Top.HS.betaR;
        surfaceLine(4) = params.Bdry->Top.HS.betaI;
        surfaceLine(5) = params.Bdry->Top.HS.rho;
        return surfaceLine;
    }
    


private:
    //默认地形
    void Default_Bot(parameters &params)const 
    {    
        auto &bot = params.Bot; // 底部边界
        //初始化数组大小
        bot.resize(1, params.NbtyPts);
        bot(0).x.x() = -HUGE1;
        bot(0).x.y() = params.Bdry->Bot.HS.Depth;
        bot(1).x.x() = HUGE1;
        bot(1).x.y() = params.Bdry->Bot.HS.Depth;
    }

    void Default_Top(parameters &params)const 
    {
        auto &top = params.Top; // 顶部边界
        top.resize(1, params.NatiPts);
        //默认地形
        top(0).x.x() = -HUGE1;
        top(0).x.y() = params.Bdry->Top.HS.Depth;
        top(1).x.x() = HUGE1;
        top(1).x.y() = params.Bdry->Top.HS.Depth;
    }




};