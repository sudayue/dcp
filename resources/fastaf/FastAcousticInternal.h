#ifndef DCP_FASTAF_FAST_ACOUSTIC_INTERNAL_H
#define DCP_FASTAF_FAST_ACOUSTIC_INTERNAL_H

#include <vector>

class bhc_interface;
/** @brief 从仍存活的原核场计算完整 TL，保持既有 Gaussian、float 运算及 double 交付顺序。
 * @note 调用者负责保持原核和共享池存活；不构造线上协议，不改变原核执行状态。
 */
std::vector<double> CalculateFastAcousticTl(const bhc_interface& interface);

#endif
