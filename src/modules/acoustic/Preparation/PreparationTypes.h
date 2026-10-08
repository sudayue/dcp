#ifndef DCP_ACOUSTIC_PREPARATION_TYPES_H
#define DCP_ACOUSTIC_PREPARATION_TYPES_H

#include <string>

#include "acoustic/Contract/SolverParameters.h"
#include "acoustic/InputContract.h"
#include "acoustic/PreparationRecord.h"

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
    InputContract effective;

    /** @brief 当前逻辑环境数组字节数，不包含编码、网络和来源预留。 */
    std::size_t EnvironmentBytes() const;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_PREPARATION_TYPES_H
