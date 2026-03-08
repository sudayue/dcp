#ifndef BOUNDARY_H
#define BOUNDARY_H
#include "bhc_params.h"

void ComputeBdryTangentNormal(parameters& params);
void GetTopSeg(const parameters& params, double r, int& i, Vector2d& rTopSeg);
void GetBotSeg(const parameters& params, double r, int& i, Vector2d& rBotSeg);

bool is_Long(const bdryType_Mode& bdryType); //是否为长输入
bool is_Short(const bdryType_Mode& bdryType); //是否为短输入
bool is_Curve(const bdryType_Mode& bdryType); //是否为曲线输入
bool is_Linear(const bdryType_Mode& bdryType);  //是否为线性输入

#endif