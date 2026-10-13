#ifndef DCP_PREPARED_FIELD_FAST_ACOUSTIC_RESULT_H
#define DCP_PREPARED_FIELD_FAST_ACOUSTIC_RESULT_H

#include <cstdint>
#include <vector>

namespace dcp::prepared_field {

/** @brief 单方位完整 TL 场；TLout[iz * NRr + ir] 为对应深度、距离处的传输损失，单位 dB。 */
struct FastAcousticResult
{
    std::uint32_t NRz = 0;
    std::uint32_t NRr = 0;
    std::uint32_t NumThreads = 0;  ///< 本次实际使用的求解线程数。
    std::vector<double> TLout;
};

}  // namespace dcp::prepared_field
#endif  // DCP_PREPARED_FIELD_FAST_ACOUSTIC_RESULT_H
