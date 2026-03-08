# 参数配置详细说明

本文档详细说明 BellhopLY 的各类参数配置方法，包括声速剖面、边界条件、波束参数、运行模式和接收位置等。

## 1. 声速剖面（SSP）配置

### 1.1 SSP_1D 结构

一维声速剖面用于描述声速随深度的变化。

```cpp
struct SSP_1D {
    VectorXd z;          // 深度数组（m）
    VectorXd rho;        // 密度数组（g/cm³）
    VectorXd alphaR;     // 纵波声速（m/s）
    VectorXd alphaI;     // 纵波衰减
    VectorXd betaR;      // 横波声速（m/s）
    VectorXd betaI;      // 横波衰减
};
```

**示例**：
```cpp
SSP_1D ssp;
ssp.z = VectorXd::LinSpaced(5, 0, 5000);       // 深度：0-5000m，5个点
ssp.alphaR.resize(5);
ssp.alphaR << 1500.0, 1495.0, 1485.0, 1490.0, 1520.0;  // 各深度声速
ssp.rho = VectorXd::Constant(5, 1.0);          // 密度：1.0 g/cm³
ssp.alphaI = VectorXd::Zero(5);                // 无衰减
ssp.betaR = VectorXd::Zero(5);
ssp.betaI = VectorXd::Zero(5);

interface.set_SSP_1D(ssp);
```

### 1.2 SSP_2D 结构

二维声速剖面用于描述声速随距离和深度的变化。

```cpp
struct SSP_2D {
    MatrixXd cMat;       // 声速矩阵（距离×深度）
    VectorXd z;          // 深度数组
    VectorXd rList;      // 距离数组
};
```

### 1.3 SSP 插值模式

| 模式 | 枚举值 | 说明 |
|------|--------|------|
| N | `MODE_N_n2Linear` | N² 线性插值 |
| C | `MODE_C_cLinear` | C 线性插值（默认） |
| P | `MODE_P_cPCHIP` | 分段三次埃尔米特插值 |
| S | `MODE_S_cCubic` | 三次样条插值 |
| A | `MODE_A_Analytic` | 解析模式 |
| Q | `MODE_Q_Quad` | 二次逼近 |

**设置方法**：
```cpp
interface.set_SSP_mode(SSP_Mode::MODE_C_cLinear);
```

### 1.4 衰减单位

| 模式 | 枚举值 | 说明 |
|------|--------|------|
| F | `MODE_F_dB_per_m_kHz` | dB/(m·kHz) |
| L | `MODE_L_params_lose` | 参数损失 |
| M | `MODE_M_dB_per_m` | dB/m |
| N | `MODE_N_Nepers_per_m` | Nepers/m |
| Q | `MODE_Q_Quality_Factor` | Q 因子 |
| W | `MODE_W_db_per_lambda` | dB/λ（默认） |

**设置方法**：
```cpp
interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);
```

---

## 2. 边界条件配置

### 2.1 边界类型

| 类型 | 枚举值 | 说明 |
|------|--------|------|
| R | `MODE_R_Rigid` | 刚性边界 |
| V | `MODE_V_Vacuum` | 真空边界（默认） |
| F | `MODE_F_File` | 从文件读取 |
| A | `MODE_A_Half_space` | 半空间边界 |
| G | `MODE_G_Grain` | 粒子边界 |

### 2.2 真空边界

最简单的边界类型，声线在边界处完全反射，无能量损失。

```cpp
interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
interface.set_bottom_Type(BC_Mode::MODE_V_Vacuum);
```

### 2.3 半空间边界

半空间边界模拟声线穿透边界进入底层介质，适用于海底沉积层建模。

```cpp
// 设置底部半空间
// 参数：深度(m), 纵波声速(m/s), 纵波衰减, 横波声速, 横波衰减, 密度(g/cm³)
interface.set_BottomLine(5000.0, 1600.0, 0.0, 0.0, 0.0, 1.8);
```

**典型海底参数**：

| 底质类型 | 声速 (m/s) | 密度 (g/cm³) |
|----------|------------|--------------|
| 砂质 | 1650-1800 | 1.8-2.0 |
| 淤泥 | 1450-1550 | 1.2-1.5 |
| 粘土 | 1500-1600 | 1.4-1.6 |
| 岩石 | 3000-6000 | 2.5-3.0 |

### 2.4 粒子边界

粒子边界用于模拟多孔介质海底。

```cpp
// 设置粒子边界
// 参数：深度(m), 粒子尺寸参数 Mz
interface.set_Bottom_Grain(5000.0, 2.5);
```

**Mz 值对应表**：

| Mz | 底质类型 |
|-----|----------|
| -1 ~ 0 | 细泥 |
| 0 ~ 2.6 | 细砂 |
| 2.6 ~ 4.5 | 中砂 |
| 4.5 ~ 6.0 | 粗砂 |
| 6.0 ~ 9.5 | 砾石 |

### 2.5 地形配置（ATI/BTY）

ATI（Above Topography Interface）用于海面地形，BTY（Bottom Topography）用于海底地形。

**边界类型**：

| 类型 | 枚举值 | 说明 |
|------|--------|------|
| CS | `MODE_CS_Curve_Short` | 曲线插值，短输入 |
| CL | `MODE_CL_Curve_Long` | 曲线插值，长输入 |
| LS | `MODE_LS_Curve_Short` | 分段线性插值，短输入（默认） |
| LL | `MODE_LL_Curve_Long` | 分段线性插值，长输入 |
| NONE | `MODE_NONE` | 无地形输入 |

**示例**：
```cpp
// 海底地形：距离-深度点对
std::vector<Vector2d> btyPts = {
    {0.0, 5000.0},      // 距离0m，深度5000m
    {5000.0, 4800.0},   // 距离5km，深度4800m
    {10000.0, 5200.0}   // 距离10km，深度5200m
};
interface.set_BTY(btyPts, bdryType_Mode::MODE_LS_Curve_Short);
```

---

## 3. 波束参数配置

### 3.1 波束类型

```cpp
interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
```

| 类型 | 适用场景 |
|------|----------|
| G | 常规计算，效率高 |
| B | 高斯波束，适合大多数场景 |
| C/R | 高精度计算，可配置更多参数 |

### 3.2 波束宽度控制

仅当选择 C 或 R 类型波束时需要配置。

```cpp
interface.set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling);
```

### 3.3 曲率变化控制

```cpp
interface.set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_S_Single);
```

### 3.4 位移类型

```cpp
interface.set_BeamShiftType(Beam_Mode::Beam_Shift_Type::MODE_N_None);
```

---

## 4. 运行模式配置

### 4.1 运行模式

```cpp
interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
```

| 模式 | 说明 |
|------|------|
| `MODE_R_Ray` | 射线模式 |
| `MODE_E_EigenRay` | 特征声线 |
| `MODE_A_Arrivals` | 到达结构 |
| `MODE_C_Coherent_TL` | 相干传播损失 |
| `MODE_I_Incoherent_TL` | 非相干传播损失 |
| `MODE_S_SemiCoherent_TL` | 半相干传播损失 |

### 4.2 网格类型

```cpp
interface.set_GridType(Grid_Mode::MODE_R_Rectangular);
```

| 类型 | 说明 |
|------|------|
| `MODE_R_Rectangular` | 矩形网格（默认） |
| `MODE_I_Irregular` | 不规则网格 |

### 4.3 声源类型

```cpp
interface.set_SourceType(Source_Mode::MODE_R_Point);
```

| 类型 | 说明 |
|------|------|
| `MODE_R_Point` | 点源（默认） |
| `MODE_X_Line` | 线源 |

---

## 5. 接收位置配置

### 5.1 声源深度（Sz）

```cpp
// 单点声源
VectorXd sz(1);
sz << 100.0;
interface.set_Sz(sz);  // 深度100m

// 多点声源（直接指定）
VectorXd sz(3);
sz << 50.0, 100.0, 150.0;
interface.set_Sz(sz);

// 等间距多点声源
interface.set_Sz(0.0, 500.0, 11);  // 0-500m，11个点
```

### 5.2 接收距离（Rr）

```cpp
// 直接指定距离点
VectorXd rr(5);
rr << 0.0, 1000.0, 2000.0, 5000.0, 10000.0;
interface.set_Rr(rr, true);  // true 表示 km 单位

// 等间距接收距离
interface.set_Rr(0.0, 10000.0, 101, true);  // 0-10km，101个点，km单位
```

### 5.3 接收深度（Rz）

```cpp
// 直接指定深度点
VectorXd rz(4);
rz << 0.0, 100.0, 200.0, 500.0;
interface.set_Rz(rz);

// 等间距接收深度
interface.set_Rz(0.0, 500.0, 51);  // 0-500m，51个点
```

---

## 6. 其他配置

### 6.1 计算范围

```cpp
interface.set_Box(10000.0f, 5000.0f);  // 距离10km，深度5km
```

### 6.2 步长

```cpp
interface.set_Deltas(0.0f);  // 0 表示自动计算步长
```

### 6.3 振速计算

```cpp
interface.set_Velocity_enable(true);  // 计算振速（默认 false）
```

### 6.4 反射系数

```cpp
std::vector<ReflectionCoef> reflTop;
ReflectionCoef rc;
rc.theta = 10.0;  // 掠射角
rc.R = 0.9;       // 反射系数幅度
rc.phi = 0.1;     // 反射系数相位
reflTop.push_back(rc);

interface.set_ReflCoef_Top(reflTop);
```

### 6.5 声源指向性

```cpp
VectorXd theta(5), pat(5);
theta << -20.0, -10.0, 0.0, 10.0, 20.0;  // 角度
pat << 0.5, 0.8, 1.0, 0.8, 0.5;          // 指向性系数
interface.set_SBP(pat, theta);
```

---

## 7. 配置示例

### 7.1 简单传播损失计算

```cpp
bhc_interface interface;
ThreadPool pool(4);
interface.setThreadPool(pool);

// 基本参数
interface.set_Freq(100.0);
interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);

// 角度
interface.set_Angle(-20.0, 20.0, 100);

// 位置
interface.set_Sz(VectorXd::Constant(1, 100.0));
interface.set_Rr(0.0, 10000.0, 101, true);
interface.set_Rz(0.0, 500.0, 51);

// SSP
SSP_1D ssp;
ssp.z = VectorXd::LinSpaced(2, 0, 5000);
ssp.alphaR = VectorXd::Constant(2, 1500.0);
ssp.rho = VectorXd::Constant(2, 1.0);
ssp.alphaI = VectorXd::Zero(2);
ssp.betaR = VectorXd::Zero(2);
ssp.betaI = VectorXd::Zero(2);
interface.set_SSP_1D(ssp);

// 边界
interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
interface.set_BottomLine(5000.0, 1600.0, 0.0, 0.0, 0.0, 1.8);

// 执行
interface.run();
```
