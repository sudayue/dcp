#ifndef DCP_TEST_SUPPORT_ACOUSTIC_MESSAGE_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_ACOUSTIC_MESSAGE_TEST_SUPPORT_H

#include <utility>
#include <vector>

#include "SectionTestSupport.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic::test_support {
/** @brief 参考消费者先按唯一准备公式展开实际阵元，再交付 v2 业务输入；codec 不生成阵元。 */
inline SectionTask TaskFromReference(const nlohmann::json& reference)
{
    auto input = InputFromReference(reference);
    auto& array = input.solver.verticalArray;
    if (array.enabled && array.actual.elementDepths.empty()) {
        std::vector<double> depths;
        depths.reserve(array.elementCount);
        for (std::size_t index = 0; index < array.elementCount; ++index) {
            depths.push_back(InputContract::SourceElementDepth(input.sourceDepth, array, index));
        }
        array.actual.elementDepths = std::move(depths);
    }
    return {{0, 0, SourceRole::kSingle}, std::move(input), {}};
}
}  // namespace dcp::acoustic::test_support

#endif  // DCP_TEST_SUPPORT_ACOUSTIC_MESSAGE_TEST_SUPPORT_H
