#include "CalculationJson.h"

namespace dcp::acoustic_plugin {
std::variant<AcousticInput, acoustic::InputFailure> DecodeCalculationRequest(std::string_view bytes)
{
    return AcousticInput::Create(bytes);
}
}  // namespace dcp::acoustic_plugin
