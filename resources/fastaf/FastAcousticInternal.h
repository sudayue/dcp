#ifndef DCP_FASTAF_FAST_ACOUSTIC_INTERNAL_H
#define DCP_FASTAF_FAST_ACOUSTIC_INTERNAL_H

#include "FastAcoustic.h"

class bhc_interface;
/** 从已完成且仍存活的原核复制有效数据；不修改求解状态。 */
FastAcousticResult BuildFastAcousticResult(const bhc_interface& interface, const FastAcousticLocalResult* tl);

#endif
