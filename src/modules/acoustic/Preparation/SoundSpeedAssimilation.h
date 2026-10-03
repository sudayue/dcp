#ifndef DCP_ACOUSTIC_SOUND_SPEED_ASSIMILATION_H
#define DCP_ACOUSTIC_SOUND_SPEED_ASSIMILATION_H

#include <optional>

#include "PreparationTypes.h"
#include "dcp/acoustic/EnvironmentOptions.h"

namespace dcp::acoustic {
/** @brief 在各距离列按原垂向核修正声速：5 点忽略缺测平滑、200 m 指数延拓、exp(-(r/L)²)。
 * @return 输入或修正结果无效时返回失败；成功为 nullopt。观测借用仅持续到返回。
 */
std::optional<PreparationFailure> ApplySoundSpeedObservation(environment::SoundSpeedSection& section,
                                                             const SoundSpeedObservation& observation);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_SOUND_SPEED_ASSIMILATION_H
