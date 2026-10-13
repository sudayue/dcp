#include "tx_vertical_array.h"

#include "sspMod.h"
#include "util.h"

#include <cmath>
#include <stdexcept>
// 构建垂直阵列的深度配置
std::vector<double> BuildTxArrayDepths(const TxVerticalArrayConfig &cfg)
{
    if (!cfg.elementDepths.empty())
    {
        return cfg.elementDepths;
    }
    if (cfg.elementCount <= 0)
    {
        throw std::runtime_error("TxVerticalArray.ElementCount must be positive");
    }
    if (cfg.elementSpacing <= 0.0)
    {
        throw std::runtime_error("TxVerticalArray.ElementSpacing must be positive");
    }

    std::vector<double> depths;
    depths.reserve(static_cast<size_t>(cfg.elementCount));
    const double centerIndex = 0.5 * static_cast<double>(cfg.elementCount - 1);
    for (int m = 0; m < cfg.elementCount; ++m)
    {
        const double dz = (static_cast<double>(m) - centerIndex) * cfg.elementSpacing;
        depths.push_back(cfg.centerDepth + dz);
    }
    return depths;
}
// 构建垂直阵列的权重配置
std::vector<TxArrayElement> BuildTxArrayWeights(
    const TxVerticalArrayConfig &cfg,
    double freqHz,
    double soundSpeed)
{
    if (cfg.amplitudeWindow != "Uniform")
    {
        throw std::runtime_error("Only Uniform TxVerticalArray amplitude window is supported");
    }
    if (soundSpeed <= 0.0)
    {
        throw std::runtime_error("TxVerticalArray reference sound speed must be positive");
    }
    if (cfg.phaseSign != -1 && cfg.phaseSign != 1)
    {
        throw std::runtime_error("TxVerticalArray.PhaseSign must be -1 or 1");
    }

    const std::vector<double> depths = BuildTxArrayDepths(cfg);
    const size_t elementCount = depths.size();
    if (elementCount == 0)
    {
        throw std::runtime_error("TxVerticalArray has no elements");
    }

    double centerDepth = cfg.centerDepth;
    if (!cfg.elementDepths.empty())
    {
        centerDepth = 0.0;
        for (const double depth : depths)
        {
            centerDepth += depth;
        }
        centerDepth /= static_cast<double>(elementCount);
    }

    const double k0 = 2.0 * pi * freqHz / soundSpeed;
    const double steerRad = cfg.steerAngleDeg * DegRad;
    const double amplitude = cfg.normalizePower?  1.0 / std::sqrt(static_cast<double>(elementCount)): 1.0;   // 归一化功率，保持总功率不变

    std::vector<TxArrayElement> elements;
    elements.reserve(elementCount);
    for (const double depth : depths)
    {
        TxArrayElement element;
        element.depth = depth;
        element.amplitude = amplitude;
        element.soundSpeed = soundSpeed;
        element.phaseRad =
            static_cast<double>(cfg.phaseSign) *k0 *(depth - centerDepth) *std::sin(steerRad);
        element.weight =amplitude * std::exp(std::complex<double>(0.0, element.phaseRad));
        elements.push_back(element);
    }
    return elements;
}

double GetTxArrayReferenceSoundSpeed(
    const parameters &params,
    double freqHz)
{
    const std::vector<double> depths = BuildTxArrayDepths(params.txVerticalArray);
    if (depths.empty())
    {
        throw std::runtime_error("TxVerticalArray has no elements");
    }

    double centerDepth = 0.0;
    for (const double depth : depths)
    {
        centerDepth += depth;
    }
    centerDepth /= static_cast<double>(depths.size());

    int iSegz = 0;
    int iSegr = 0;
    SSPOutput sspOut;
    EvaluateSSP(
        Vector2d(0.0, centerDepth),
        freqHz,
        iSegz,
        iSegr,
        *params.SSP,
        sspOut);

    const double soundSpeed = sspOut.c.real();
    if (!std::isfinite(soundSpeed) || soundSpeed <= 0.0)
    {
        throw std::runtime_error("Unable to evaluate a valid sound speed at the TxVerticalArray center");
    }
    return soundSpeed;
}
// 合并垂直阵列的声压
void CombineTxVerticalArrayPressure(
    const parameters &params,
    bhc_output &output)
{
    if (!params.txVerticalArray.enable)
    {
        output.u_VerticalArray.clear();
        output.txArrayElements.clear();
        return;
    }
    if (!output.u_AllSources)
    {
        throw std::runtime_error("Vertical array pressure requires coherent complex pressure output");
    }

    const double soundSpeed =
        GetTxArrayReferenceSoundSpeed(params, params.freqinfo->freq);
    output.txArrayElements = BuildTxArrayWeights(
        params.txVerticalArray,
        params.freqinfo->freq,
        soundSpeed);
    if (static_cast<int>(output.txArrayElements.size()) != params.Pos->NSz)
    {
        throw std::runtime_error("TxVerticalArray element count does not match source depth count");
    }

    const size_t fieldSize =
        static_cast<size_t>(params.Pos->NRz_per_range) *
        static_cast<size_t>(params.Pos->NRr);
    output.u_VerticalArray.assign(fieldSize, std::complex<float>(0.0f, 0.0f));

    // In Incoherent/SemiCoherent mode, Bellhop supplies a real equivalent
    // amplitude per element. Array phase weights are then applied between
    // elements, forming a path-incoherent / element-phased hybrid model.
    for (int isz = 0; isz < params.Pos->NSz; ++isz)
    {
        const std::complex<float> weight(
            static_cast<float>(output.txArrayElements[isz].weight.real()),
            static_cast<float>(output.txArrayElements[isz].weight.imag()));
        const size_t sourceOffset =
            static_cast<size_t>(isz) * fieldSize;
        const std::complex<float> *sourceField =
            output.u_AllSources + sourceOffset;
        for (size_t addr = 0; addr < fieldSize; ++addr)
        {
            output.u_VerticalArray[addr] += weight * sourceField[addr];
        }
    }
}
