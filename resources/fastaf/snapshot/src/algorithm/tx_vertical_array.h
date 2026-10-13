#ifndef TX_VERTICAL_ARRAY_H
#define TX_VERTICAL_ARRAY_H

#include "bhc_params.h"
// 构建垂直阵列的深度配置
std::vector<double> BuildTxArrayDepths(const TxVerticalArrayConfig &cfg);
// 构建垂直阵列的权重配置
std::vector<TxArrayElement> BuildTxArrayWeights(
    const TxVerticalArrayConfig &cfg,
    double freqHz,
    double soundSpeed);
double GetTxArrayReferenceSoundSpeed(
    const parameters &params,
    double freqHz);
// 合并垂直阵列的声压
void CombineTxVerticalArrayPressure(
    const parameters &params,
    bhc_output &output);

#endif
