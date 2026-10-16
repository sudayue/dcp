#include "paramsBase.h"

class output_Eigen : public outputBase
{
public:
    output_Eigen() {};
    virtual ~output_Eigen() {};

    virtual void Init(bhc_output &output) const override
    {
        output.eigenInfo.hits = nullptr;
        output.eigenInfo.neigen = 0;
        output.eigenInfo.eigenRayInfo = new RayInfo();
    }

    virtual void Preprocess(parameters &params, bhc_output &output) const override
    {

        constexpr size_t hitsMemFraction = 500; // 最多500条声线
        constexpr size_t maxHits = 10000;       // 最多1w个特征声线

        if (!output.eigenInfo.hits)
        {
            output.eigenInfo.hits = new EigenHit[maxHits * hitsMemFraction];
        }

        output.eigenInfo.neigen = 0;
        if (!output.eigenInfo.eigenRayInfo) {
            output.eigenInfo.eigenRayInfo = new RayInfo();
        }
        output.eigenInfo.eigenRayInfo->clear();
    }
    virtual void ClearResults(parameters &, bhc_output &output) const override
    {
        output.eigenInfo.neigen = 0;
        if (output.eigenInfo.eigenRayInfo) 
        {
            output.eigenInfo.eigenRayInfo->clear();
        }
    }
    virtual void Finalize(bhc_output &output) const override
    {
        if (output.eigenInfo.hits != nullptr)
        {
            delete[] output.eigenInfo.hits;
            output.eigenInfo.hits = nullptr;
        }
        if (output.eigenInfo.eigenRayInfo)
        {
            delete output.eigenInfo.eigenRayInfo;
            output.eigenInfo.eigenRayInfo = nullptr;
        }
    }
};
