#ifndef DCP_ACOUSTIC_PREPARATION_TYPES_H
#define DCP_ACOUSTIC_PREPARATION_TYPES_H

#include <string>

#include "Protocol/Acoustic/SectionMessages.h"
#include "dcp/acoustic/SolverParameters.h"

namespace dcp::acoustic {
enum class PreparationCode
{
    kInvalidInput,
    kDataError,
    kCapacity
};
struct PreparationFailure
{
    PreparationCode code;
    std::string message;
};
struct PreparedSection
{
    SectionInput input;
    PreparationRecord preparation;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PREPARATION_TYPES_H
