#ifndef DCP_ACOUSTIC_TRANSMISSION_LOSS_H
#define DCP_ACOUSTIC_TRANSMISSION_LOSS_H

#include <complex>
#include <cstddef>
#include <vector>

namespace dcp::acoustic {
struct TransmissionLoss
{
    std::vector<double> tlDb;
    double minTlDb = 0.0;
    double displayMinTlDb = 0.0;
};
/** @brief 保留原 float 声强、double 高斯平滑、float dB 和显示统计顺序；输入已验证维度。 */
TransmissionLoss ConvertTransmissionLoss(const std::vector<std::complex<float>>& pressure, std::size_t rows,
                                         std::size_t columns, std::size_t rayCount);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TRANSMISSION_LOSS_H
