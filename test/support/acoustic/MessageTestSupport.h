#ifndef DCP_TEST_SUPPORT_ACOUSTIC_MESSAGE_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_ACOUSTIC_MESSAGE_TEST_SUPPORT_H

#include "SectionTestSupport.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic::test_support {
inline SectionTaskMessage TaskFromReference(const nlohmann::json& reference)
{
    return {
        {"baseline-calculation", "baseline-section", 0, SourceRole::kSingle, 0.0}, {}, InputFromReference(reference)
    };
}
}  // namespace dcp::acoustic::test_support
#endif  // DCP_TEST_SUPPORT_ACOUSTIC_MESSAGE_TEST_SUPPORT_H
