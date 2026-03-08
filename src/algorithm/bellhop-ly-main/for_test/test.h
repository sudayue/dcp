#ifndef TEST_H
#define TEST_H

#include "bhc_interface.h"


std::vector<Eigen::Vector2d> generateGaussianTerrain(double A, double x0, double sigma, double base_depth, int num_points, double x_start, double x_end);
void Munk(); //测试Munk
void Munk_Bty(); //带高斯海底的Munk



void DickinsB(); //测试DickinsB声线计算

void DickinsBray(); //测试DickinsBray声线计算

void Gulf_ray_rd(); //测试Gulf_ray_rd声线计算

void GulfB_rd_geo(); //测试GulfB_rd_geo声线计算

void Seamount_R(); //6.2高斯海山

void Varbounds_C();//6.3变化边界

void gulf_Raytrace(); //6.4声速场中的声线轨迹


void test_Arr(); //测试到达结构

RayInfo memory_Copy_Ray(); //测试 ray 内存拷贝
Field_output memory_Copy_Field(bool is_deep_copy); //测试 field 内存拷贝

void test_write_json(std::string filename);
void test_read_json(std::string filename);


#endif /* TEST_H */

