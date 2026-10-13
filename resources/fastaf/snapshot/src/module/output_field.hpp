#include "paramsBase.h"

class output_Field : public outputBase
{
public:
    output_Field() {};
    virtual ~output_Field() {};

    virtual void Init(bhc_output &output) const override
    {
        output.u_AllSources = nullptr;
        output.v_AllSources = nullptr;
        output.h_AllSources = nullptr;
        output.u_VerticalArray.clear();
        output.txArrayElements.clear();
        output.broadbandIntensity.clear();
        output.broadbandFrequencies.clear();
        output.broadbandWeights.clear();
        output.txArrayElementsByFrequency.clear();
        // std::cout << "output_Field::Init() is called" << std::endl;
    }

    virtual void Preprocess(parameters &params, bhc_output &output) const override
    {
        auto &pos = params.Pos;
        size_t N = (size_t)pos->NSz * (size_t)pos->NRz_per_range * (size_t)pos->NRr;
        if (!output.u_AllSources)
        {
            output.u_AllSources = new std::complex<float>[N];
        }
        if (params.is_Velocity && !output.v_AllSources)
        {
            output.v_AllSources = new std::complex<float>[N];
            output.h_AllSources = new std::complex<float>[N];
        }
        // std::cout << "output_Field::Preprocess() is called" << std::endl;
    }

    virtual void ClearResults(parameters &params, bhc_output &output) const override
    {
        auto &pos = params.Pos;
        size_t N = (size_t)pos->NSz * (size_t)pos->NRz_per_range * (size_t)pos->NRr;
        if (output.u_AllSources)
        {
            std::fill(output.u_AllSources, output.u_AllSources + N, std::complex<float>(0.0f, 0.0f));
        }
        if (params.is_Velocity)
        {
            if (output.v_AllSources)
            {
                std::fill(output.v_AllSources, output.v_AllSources + N, std::complex<float>(0.0f, 0.0f));
            }
            if (output.h_AllSources)
            {
                std::fill(output.h_AllSources, output.h_AllSources + N, std::complex<float>(0.0f, 0.0f));
            }
        }
        output.u_VerticalArray.clear();
        output.txArrayElements.clear();
        output.broadbandIntensity.clear();
        output.broadbandFrequencies.clear();
        output.broadbandWeights.clear();
        output.txArrayElementsByFrequency.clear();
    }
    virtual void Finalize(bhc_output &output) const override
    {
        if (output.u_AllSources)
        {
            delete[] output.u_AllSources;
            output.u_AllSources = nullptr;
        }
        if (output.v_AllSources)
        {
            delete[] output.v_AllSources;
            output.v_AllSources = nullptr;
        }
        if (output.h_AllSources)
        {
            delete[] output.h_AllSources;
            output.h_AllSources = nullptr;
        }
        output.u_VerticalArray.clear();
        output.txArrayElements.clear();
        output.broadbandIntensity.clear();
        output.broadbandFrequencies.clear();
        output.broadbandWeights.clear();
        output.txArrayElementsByFrequency.clear();
    }

    // 运算结束后对声压进行距离缩放处理
    void PostProcessTL(const parameters &params, bhc_output &output)
    {
        for (int isz = 0; isz < params.Pos->NSz; isz++)
        {
            int iSegr = 0;
            int iSegz = 0;
            Vector2d xs = Vector2d(0.0, params.Pos->Sz[isz]);
            SSPOutput sspOut;

            EvaluateSSP(xs, params.freqinfo->freq, iSegz, iSegr, *params.SSP, sspOut);

            ScalePressure(params.Angles->Dalpha,
                          sspOut.c.real(),
                          params.Pos->Rr,
                          &output.u_AllSources[GetFieldAddr(isz, 0, 0, params.Pos)],
                          params.Pos->NRz,
                          params.Pos->NRr,
                          params.freqinfo->freq,
                          params.Beam);

            if (params.is_Velocity)
            {
                ScalePressure(params.Angles->Dalpha,
                              sspOut.c.real(),
                              params.Pos->Rr,
                              &output.v_AllSources[GetFieldAddr(isz, 0, 0, params.Pos)],
                              params.Pos->NRz,
                              params.Pos->NRr,
                              params.freqinfo->freq,
                              params.Beam);

                ScalePressure(params.Angles->Dalpha,
                              sspOut.c.real(),
                              params.Pos->Rr,
                              &output.h_AllSources[GetFieldAddr(isz, 0, 0, params.Pos)],
                              params.Pos->NRz,
                              params.Pos->NRr,
                              params.freqinfo->freq,
                              params.Beam);
            }
        }
    }
};
