#ifndef DCP_ACOUSTIC_TL_REQUEST_H
#define DCP_ACOUSTIC_TL_REQUEST_H

#include "CalculationParameters.h"
#include "EnvironmentOptions.h"

namespace dcp::acoustic {
/** @brief 一次完整声场计算；活动调用期间请求必须有效且只读。 */
struct TlRequest
{
    CalculationParameters calculation;
    EnvironmentOptions environment;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_TL_REQUEST_H
