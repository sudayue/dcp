#ifndef DCP_FASTAF_FAST_ACOUSTIC_INTERNAL_H
#define DCP_FASTAF_FAST_ACOUSTIC_INTERNAL_H

#include "FastAcoustic.h"

class bhc_interface;
namespace fast_acoustic_result {
struct RequestContext;
}

/** @brief 从仍存活的单频矩形原核场计算完整 TL，保持既有 Gaussian、float 运算及 double 交付顺序。
 * @note 调用者负责保持原核和共享池存活；不构造线上协议，不改变原核执行状态。
 */
FastAcousticLocalResult CalculateFastAcousticTl(const bhc_interface& interface);

/** @brief 从有效原核快照生成完整binary；只借用至返回，失败不交付部分正文。
 * @pre execution已成功完成run，context来自同一请求；选择TL时，tl是该快照的CalculateFastAcousticTl结果。
 * @note 复用原核有效范围及TL数值保证，编码约束线上表示、计长、容量并调用检查点。
 */
std::string EncodeFastAcousticResult(
    const bhc_interface& execution, const fast_acoustic_result::RequestContext& context,
    const FastAcousticLocalResult* tl, const FastAcousticOutputOptions& options
);

#endif
