#include "VerticalArray.h"

#include <cmath>
#include <stdexcept>

#include "Interpolation.h"
#include "SoundSpeed.h"

namespace dcp::acoustic::engine {

std::vector<double> BuildTxArrayDepths(const TxVerticalArrayConfig& cfg)
{
    if (!cfg.actual.elementDepths.empty()) {
        return cfg.actual.elementDepths;
    }
    if (cfg.elementCount <= 0) {
        throw std::runtime_error("TxVerticalArray.ElementCount must be positive");
    }
    if (cfg.elementSpacing <= 0.0) {
        throw std::runtime_error("TxVerticalArray.ElementSpacing must be positive");
    }

    std::vector<double> depths;
    depths.reserve(static_cast<size_t>(cfg.elementCount));
    const double centerIndex = 0.5 * static_cast<double>(cfg.elementCount - 1);
    for (int m = 0; m < cfg.elementCount; ++m) {
        const double dz = (static_cast<double>(m) - centerIndex) * cfg.elementSpacing;
        depths.push_back(cfg.centerDepth + dz);
    }
    return depths;
}

std::vector<TxArrayElement> BuildTxArrayWeights(const TxVerticalArrayConfig& cfg, double freqHz, double soundSpeed)
{
    if (cfg.amplitudeWindow != "Uniform") {
        throw std::runtime_error("Only Uniform TxVerticalArray amplitude window is supported");
    }
    if (soundSpeed <= 0.0) {
        throw std::runtime_error("TxVerticalArray reference sound speed must be positive");
    }
    if (cfg.actual.phaseSign != -1 && cfg.actual.phaseSign != 1) {
        throw std::runtime_error("TxVerticalArray.PhaseSign must be -1 or 1");
    }

    const std::vector<double> depths = BuildTxArrayDepths(cfg);
    const size_t elementCount = depths.size();
    if (elementCount == 0) {
        throw std::runtime_error("TxVerticalArray has no elements");
    }

    double centerDepth = cfg.centerDepth;
    if (!cfg.actual.elementDepths.empty()) {
        centerDepth = 0.0;
        for (const double depth : depths) {
            centerDepth += depth;
        }
        centerDepth /= static_cast<double>(elementCount);
    }

    const double k0 = 2.0 * kPi * freqHz / soundSpeed;
    const double steerRad = cfg.actual.steeringAngle * kDegRad;
    const double amplitude = cfg.actual.normalizePower ? 1.0 / std::sqrt(static_cast<double>(elementCount)) : 1.0;

    std::vector<TxArrayElement> elements;
    elements.reserve(elementCount);
    for (const double depth : depths) {
        TxArrayElement element;
        element.depth = depth;
        element.amplitude = amplitude;
        element.soundSpeed = soundSpeed;
        element.phase = static_cast<double>(cfg.actual.phaseSign) * k0 * (depth - centerDepth) * std::sin(steerRad);
        element.weight = amplitude * std::exp(std::complex<double>(0.0, element.phase));
        elements.push_back(element);
    }
    return elements;
}

double GetTxArrayReferenceSoundSpeed(const EngineParameters& params)
{
    const std::vector<double> depths = BuildTxArrayDepths(params.txVerticalArray);
    if (depths.empty()) {
        throw std::runtime_error("TxVerticalArray has no elements");
    }

    double centerDepth = 0.0;
    for (const double depth : depths) {
        centerDepth += depth;
    }
    centerDepth /= static_cast<double>(depths.size());

    int iSegz = 0;
    int iSegr = 0;
    SSPOutput sspOut;
    EvaluateSSP(Vector2d(0.0, centerDepth), iSegz, iSegr, *params.ssp, sspOut);

    const double soundSpeed = sspOut.c.real();
    if (!std::isfinite(soundSpeed) || soundSpeed <= 0.0) {
        throw std::runtime_error("Unable to evaluate a valid sound speed at the TxVerticalArray center");
    }
    return soundSpeed;
}

void CombineTxVerticalArrayPressure(const EngineParameters& params, EngineOutput& output)
{
    if (!params.txVerticalArray.enable) {
        output.arrayPressure.clear();
        output.arrayElements.clear();
        return;
    }
    if (output.pressure.empty()) {
        throw std::runtime_error("Vertical array pressure requires coherent complex pressure output");
    }

    const double soundSpeed = GetTxArrayReferenceSoundSpeed(params);
    output.arrayElements = BuildTxArrayWeights(params.txVerticalArray, params.freqinfo->freq, soundSpeed);
    if (static_cast<int>(output.arrayElements.size()) != params.pos->nSz) {
        throw std::runtime_error("TxVerticalArray element count does not match source depth count");
    }

    const size_t fieldSize = static_cast<size_t>(params.pos->nRzPerRange) * static_cast<size_t>(params.pos->nRr);
    output.arrayPressure.assign(fieldSize, std::complex<float>(0.0f, 0.0f));

    for (int isz = 0; isz < params.pos->nSz; ++isz) {
        const std::complex<float> weight(
            static_cast<float>(output.arrayElements[isz].weight.real()),
            static_cast<float>(output.arrayElements[isz].weight.imag())
        );
        const size_t sourceOffset = static_cast<size_t>(isz) * fieldSize;
        const std::complex<float>* sourceField = output.pressure.data() + sourceOffset;
        for (size_t addr = 0; addr < fieldSize; ++addr) {
            output.arrayPressure[addr] += weight * sourceField[addr];
        }
    }
}
}  // namespace dcp::acoustic::engine
