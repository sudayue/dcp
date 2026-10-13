#include "paramsBase.h"

class output_arr : public outputBase {
public:
    output_arr(){};
    virtual ~output_arr(){};

    virtual void Init(bhc_output &output)const override {
        output.arrInfo.Arr = nullptr;
        output.arrInfo.NArr = VectorXi::Zero(0);
        output.arrInfo.MaxNPerSource = VectorXi::Zero(0);
        output.arrInfo.MaxNArr = 1;
    }

    virtual void Preprocess(parameters &params,bhc_output & output)const override 
    {
        auto &arrInfo = output.arrInfo;
        //最大接收
        int nSrcs = params.Pos->NSz;
        int nSrcsRecvs = nSrcs * params.Pos->NRr * params.Pos->NRz_per_range; //总接收点数
        int MaxNArr = std::max(ArrivalsStorage/nSrcsRecvs, MinNArr);//每个接收器最多接收数量
        

        if(MaxNArr<MinNArr)
        {   
            //报错
            std::cout << "Error: MaxNArr < MinNArr!" << std::endl;
          return;      
        }


        arrInfo.MaxNArr = MaxNArr; // 最大接收点个数
        arrInfo.MaxNPerSource = VectorXi::Zero(nSrcs); // 每个源点最多接收数量
        arrInfo.NArr = VectorXi::Zero(nSrcsRecvs); // 每个源点实际接收数量

        if(!arrInfo.Arr)
        {
            arrInfo.Arr = new Arrival[nSrcsRecvs*MaxNArr]; // 初始化接收点数组
        }

        memset(arrInfo.Arr, 0, nSrcsRecvs * (size_t)arrInfo.MaxNArr * sizeof(Arrival));
    }

    virtual void ClearResults(parameters &params,bhc_output & output)const override 
    {       
        auto &arrInfo = output.arrInfo;
        int nSrcsRecvs = params.Pos->NSz * params.Pos->NRr * params.Pos->NRz_per_range;

        // 如果 Arr 存在，就清零内存
        if (arrInfo.Arr != nullptr && nSrcsRecvs > 0 && arrInfo.MaxNArr > 0) {
            std::memset(arrInfo.Arr, 0,
                        static_cast<size_t>(nSrcsRecvs) * static_cast<size_t>(arrInfo.MaxNArr) * sizeof(Arrival));
        }

        // 清空每个接收点的实际接收数量
        if (arrInfo.NArr.size() > 0) {
            arrInfo.NArr.setZero();
        }

        // 可选：清空每个源点的最大接收数量
        if (arrInfo.MaxNPerSource.size() > 0) {
            arrInfo.MaxNPerSource.setZero();
        }
    }

    virtual void Finalize(bhc_output & output)const override 
    {   
        if(output.arrInfo.Arr)
        {
            delete[] output.arrInfo.Arr;
            output.arrInfo.Arr = nullptr;
        }
        // ** 可注释掉
        if(output.u_AllSources)
        {
            delete[] output.u_AllSources;
            output.u_AllSources = nullptr;
        }

        if(output.v_AllSources)
        {
            delete[] output.v_AllSources;
            output.v_AllSources = nullptr;
        }

        if(output.h_AllSources)
        {
            delete[] output.h_AllSources;
            output.h_AllSources = nullptr;
        }
        // ** 注释掉 **//
    }

};


