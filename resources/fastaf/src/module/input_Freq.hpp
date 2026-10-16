#include "paramsBase.h"

class input_Freq : public paramsBase {
public:
    input_Freq(){}
    virtual ~input_Freq(){}

    virtual void Init(parameters &params)const override {}

    virtual void Default(parameters &params)const override 
    {
        auto &freqinfo = params.freqinfo;
        freqinfo->Nfreq = 1;
        freqinfo->freq = 100;
        freqinfo->freqvec.resize(1);
        freqinfo->freqvec[0] = 100;
        freqinfo->weights.resize(1);
        freqinfo->weights[0] = 1.0;
        
        //std::cout<<"input_Freq::Default() is called!"<<std::endl;
    }

    virtual void Preprocess(parameters &params)const override 
    {
        //std::cout<<"input_Freq::Preprocess() is called!"<<std::endl;
    }

    void set_freq(parameters &params,double freq)
    {
        auto &freqinfo = params.freqinfo;
        freqinfo->Nfreq = 1;
        freqinfo->freq = freq;
        freqinfo->freqvec.resize(1);
        freqinfo->freqvec(0) = freq;
        freqinfo->weights.resize(1);
        freqinfo->weights(0) = 1.0;
    }
    void set_freqvec(parameters &params,VectorXd freqvec)
    {
        auto &freqinfo = params.freqinfo;
        if (freqvec.size() == 0)
        {
            throw std::runtime_error("Frequency vector cannot be empty");
        }
        if ((freqvec.array() <= 0.0).any())
        {
            throw std::runtime_error("All frequencies must be positive");
        }
        freqinfo->Nfreq = freqvec.size();
        freqinfo->freqvec = freqvec;
        freqinfo->freq = freqvec.mean();
        freqinfo->weights =
            VectorXd::Ones(freqvec.size()) / static_cast<double>(freqvec.size());
    }

    void set_frequency_weights(parameters &params, const VectorXd &weights)
    {
        auto &freqinfo = params.freqinfo;
        if (weights.size() != freqinfo->Nfreq)
        {
            throw std::runtime_error("FrequencyWeights size must match freq size");
        }
        if ((weights.array() < 0.0).any() || weights.sum() <= 0.0)
        {
            throw std::runtime_error(
                "FrequencyWeights must be non-negative and have a positive sum");
        }
        freqinfo->weights = weights / weights.sum();
    }

    double get_freq(const parameters &params)const
    {
        auto &freqinfo = params.freqinfo;
        return freqinfo->freq;
    }



};
