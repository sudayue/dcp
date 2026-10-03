#ifndef DCP_ACOUSTIC_MESSAGE_TEST_SUPPORT_H
#define DCP_ACOUSTIC_MESSAGE_TEST_SUPPORT_H

#include "Protocol/Acoustic/SectionMessages.h"
#include "SectionTestSupport.h"

namespace dcp::acoustic::test_support {
inline SectionTaskMessage TaskFromReference(const nlohmann::json& reference)
{
    return {
        {"baseline-calculation", "baseline-section", 0, SourceRole::kSingle, 0.0}, {}, InputFromReference(reference)
    };
}
}  // namespace dcp::acoustic::test_support
#endif  // DCP_ACOUSTIC_MESSAGE_TEST_SUPPORT_H
