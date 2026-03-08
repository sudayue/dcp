
#include "paramsBase.h"

class input_SSP : public paramsBase {
public:
input_SSP() {}
    virtual ~input_SSP() {}

    // 初始化函数
    virtual void Init(parameters &params) const override {
        auto &ssp = params.SSP;
        ssp->NPts = 2;
        ssp->is_2D = false; // 默认为1D声速剖面
    }

    // 设置默认值
    virtual void Default(parameters &params) const override {
        setDefaultValues(params);
        //std::cout<<"input_SSP::Default() is called!"<<std::endl;
    }

    // 运行前的预处理
    virtual void Preprocess(parameters &params) const override
    {   
        auto &ssp = params.SSP;
        ssp->c.resize(ssp->NPts);
        ssp->cz.resize(ssp->NPts);

        for(int iz = 0;iz < ssp->NPts;++iz)
        {
            ssp->c(iz) = CRCI(ssp->z(iz),ssp->alphaR(iz),ssp->alphaI(iz),params.freqinfo->freq,params.freqinfo->freq,
                                ssp->AttenUnit,params.ft);
            if (iz>0)
            {
                ssp->cz[iz - 1] = (ssp->c[iz] - ssp->c[iz - 1])
                    / (ssp->z[iz] - ssp->z[iz - 1]);
            }
            
        }
        ssp->cz[ssp->NPts - 1] = std::complex<double>(NAN, NAN);

        switch (ssp->Type)
        {
        case SSP_Mode::MODE_N_n2Linear :{ // N-n^2线性插值
            ssp->n2.resize(ssp->NPts);
            ssp->n2z.resize(ssp->NPts);

            for (int i = 0; i < ssp->NPts; i++) {
                ssp->n2[i] = 1.0 / SQ(ssp->c[i]);
            }
            // compute gradient, n2z
            for(int32_t iz = 1; iz < ssp->NPts; ++iz) {
                ssp->n2z[iz - 1] = (ssp->n2[iz] - ssp->n2[iz - 1])
                    / (ssp->z[iz] - ssp->z[iz - 1]);
            }
            break;
        }

        case SSP_Mode::MODE_P_cPCHIP :{ // P-cPCHIP插值
            // compute coefficients of std cubic polynomial: c0 + c1*x + c2*x + c3*x
            //
            
            ssp->cCoef.resize(4, ssp->NPts);
            ssp->CSWork.resize(4,ssp->NPts);
            PCHIP(ssp->z, ssp->c, ssp->NPts, ssp->cCoef, ssp->CSWork);
            

        }break; // P-cPCHIP插值
        case SSP_Mode::MODE_S_cCubic :{
            ssp->cSpline.resize(4, ssp->NPts);
            

            // 将 c 中的数据复制到 cSpline 的第一行
            for (int i = 0; i < ssp->c.size(); ++i) {
                ssp->cSpline(0, i) = ssp->c(i); // 第一行

            }
            // Compute spline coefficients
            int iBCBeg = 0;
            int iBCEnd = 0;
            CSpline(ssp->z, ssp->cSpline, ssp->NPts, iBCBeg, iBCEnd, ssp->NPts);
        }break; // S-c三次样条插值

        case SSP_Mode::MODE_Q_Quad :{
            ssp->czMat.resize(ssp->NPts - 1, ssp->Nr);

            for(int32_t iSegt = 0; iSegt < ssp->Nr; ++iSegt) {
                for(int32_t iz2 = 1; iz2 < ssp->NPts; ++iz2) {
                    double delta_z = ssp->z(iz2) - ssp->z(iz2 - 1);
                    ssp->czMat((iz2 - 1),iSegt)
                        = (ssp->cMat(iz2,iSegt)
                           - ssp->cMat((iz2 - 1),iSegt))
                        / delta_z;
                        
                }
            }
        }break; // Q-Quad插值
        

        case SSP_Mode::MODE_C_cLinear:{}break; // C-c线性插值
        case SSP_Mode::MODE_A_Analytic:{}break; // A-Analytic插值
        default:
            break;
        }


        //std::cout<<"input_SSP::Preprocess() is called!"<<std::endl;
    }


    // 设置SSP的方法
    void set_SSP_1D(parameters &params, SSP_1D&sspInput) const {
        auto &ssp = params.SSP;
        ssp->NPts = sspInput.z.size(); // 用深度序列的长度来设置SSP的点数
        ssp->Nz = sspInput.z.size();
        ssp->Nr = 1;
        // 检查输入向量的大小是否匹配
        if (sspInput.alphaR.size() != ssp->NPts || sspInput.alphaI.size() != ssp->NPts || sspInput.rho.size() != ssp->NPts ||
            sspInput.betaR.size() != ssp->NPts || sspInput.betaI.size() != ssp->NPts || sspInput.z.size() != ssp->NPts) {
            std::cerr << "Error: Input vector sizes do not match NPts." << std::endl;
            return;
        }

        // 更新数据
        ssp->alphaR = sspInput.alphaR;
        ssp->alphaI = sspInput.alphaI;
        ssp->rho    = sspInput.rho;
        ssp->betaR  = sspInput.betaR;
        ssp->betaI  = sspInput.betaI;
        ssp->z      = sspInput.z;
        ssp->is_2D = false; // 默认为1D声速剖面
        
        // 更新边界条件
        params.Bdry->Bot.HS.Depth = ssp->z[ssp->NPts - 1];
        
    }
    
    // 设置SSP的方法
    void set_SSP_2D(parameters &params, SSP_2D &sspInput) const {

            auto &ssp = params.SSP;
            // 检查输入向量和矩阵的大小是否匹配
            if (sspInput.z.size() <= 0 || sspInput.rList.size() <= 0) {
                std::cerr << "Error: Input vectors cannot be empty." << std::endl;
                return;
            }
    
            if (sspInput.cMat.rows() != sspInput.z.size() || sspInput.cMat.cols() != sspInput.rList.size()) {
                std::cerr << "Error: cMat dimensions do not match input vectors." << std::endl;
                return;
            }
    
            // 更新数据
            ssp->NPts = sspInput.z.size(); // 用深度序列的长度来设置SSP的点数
            ssp->Nz = sspInput.z.size();
            ssp->Nr = sspInput.rList.size();
            // 直接赋值给 Eigen::VectorXd 和 MatrixXd 成员变量
            ssp->z = sspInput.z;
            ssp->Seg.r = sspInput.rList;
            ssp->cMat = sspInput.cMat;
            ssp->is_2D = true; // 设置为2D声速剖面
            this->set_SSP_mode(params, SSP_Mode::MODE_Q_Quad); // 设置插值模式为 Q-Quad 插值

    }


    void set_AttenUnit(parameters &params, Atten_Mode unit) const {
        params.SSP->AttenUnit = unit;
        params.AttenUnit = unit;
    }



    // 设置SSP模式
    void set_SSP_mode(parameters &params, SSP_Mode mode) const {   
        auto &ssp = params.SSP;
        switch(mode) {
            case SSP_Mode::MODE_N_n2Linear:
                ssp->Type = SSP_Mode::MODE_N_n2Linear;
                break;            
            case SSP_Mode::MODE_C_cLinear:
                ssp->Type = SSP_Mode::MODE_C_cLinear;
                break;
            case SSP_Mode::MODE_P_cPCHIP:
                ssp->Type = SSP_Mode::MODE_P_cPCHIP;
                break;
            case SSP_Mode::MODE_S_cCubic:
                ssp->Type = SSP_Mode::MODE_S_cCubic;
                break;
            case SSP_Mode::MODE_A_Analytic:
                ssp->Type = SSP_Mode::MODE_A_Analytic;
                break;
            case SSP_Mode::MODE_Q_Quad:
                ssp->Type = SSP_Mode::MODE_Q_Quad;
                break;
            default:
                ssp->Type = SSP_Mode::MODE_N_n2Linear; // 默认情况
                break;  
        }
    }

    
    SSP_1D get_SSP_1D(const parameters &params) const {
        SSP_1D sspOutput;
        auto &ssp = params.SSP;
        sspOutput.z = ssp->z;
        sspOutput.alphaR = ssp->alphaR;
        sspOutput.alphaI = ssp->alphaI;
        sspOutput.rho = ssp->rho;
        sspOutput.betaR = ssp->betaR;
        sspOutput.betaI = ssp->betaI;
        return sspOutput;
    }

    SSP_2D get_SSP_2D(const parameters &params) const {
        SSP_2D sspOutput;
        auto &ssp = params.SSP;
        sspOutput.z = ssp->z;
        sspOutput.rList = ssp->Seg.r;
        sspOutput.cMat = ssp->cMat;
        return sspOutput;
    }










private:
    // 设置默认值的私有方法
    void setDefaultValues(parameters &params) const {
        auto &ssp = params.SSP;
        
        this->set_SSP_mode(params, SSP_Mode::MODE_N_n2Linear); // 默认模式为 N-n^2线性插值
        ssp->AttenUnit = Atten_Mode::MODE_W_db_per_lambda; // 默认为衰减单位为 dB/λ(波长)
        //初始化数组大小
        ssp->z.resize(2);
        ssp->alphaR.resize(2);
        ssp->alphaI.resize(2);
        ssp->rho.resize(2);
        ssp->betaR.resize(2);
        ssp->betaI.resize(2);

        ssp->z[0] = float(0.0);
        ssp->z[1] = float(5000.0);
        ssp->Nr = ssp->Nx = ssp->Ny = 0;
        
        // 初始化值
        for(int32_t i = 0; i < 2; ++i) {
            ssp->alphaR[i] = float(1500.0);
            ssp->alphaI[i] = float(0.0);
            ssp->rho[i]    = float(1.0);
            ssp->betaR[i]  = float(0.0);
            ssp->betaI[i]  = float(0.0);
        }

        params.Bdry->Bot.HS.Depth = ssp->z[1]; 

    }
    };