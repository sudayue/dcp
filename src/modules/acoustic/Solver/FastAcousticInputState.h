#ifndef DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_STATE_H
#define DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_STATE_H

#include "Engine/EngineParameters.h"
#include "FastAcousticInput.h"
#include "acoustic/SectionResult.h"

namespace dcp::acoustic {
/** @brief 每次求解独占的参数值；引擎中的指针仅借用同一对象的值成员。 */
struct FastAcousticInput::Impl
{
    std::size_t reservedInputBytes = 0;
    SectionResult result;
    engine::FreqInfo frequency{};
    engine::Position positions{};
    engine::BeamStructure beam{};
    engine::SSPStructure soundSpeed{};
    engine::AnglesStructure angles{};
    engine::BdryType boundary{};
    engine::SrcBmPat sourcePattern{};
    engine::EngineParameters parameters{};
    Impl()
    {
        parameters.freqinfo = &frequency;
        parameters.pos = &positions;
        parameters.beam = &beam;
        parameters.ssp = &soundSpeed;
        parameters.angles = &angles;
        parameters.bdry = &boundary;
        parameters.sbp = &sourcePattern;
    }
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_FAST_ACOUSTIC_INPUT_STATE_H
