# 使用示例

本文档提供 BellhopLY 的各种使用示例，包括射线追踪、传播损失计算、到达结构计算等场景。

## 1. 基础射线追踪

### 1.1 从 JSON 文件加载

```cpp
#include "bhc_interface.h"
#include "ThreadPool.h"

int main() {
    // 创建接口实例
    bhc_interface interface;
    
    // 从 JSON 文件加载参数
    interface.from_json("config.json");
    
    // 设置线程池
    int numThreads = 4;
    ThreadPool threadPool(numThreads);
    interface.setThreadPool(threadPool);
    
    // 执行射线追踪
    interface.runRay();
    
    // 导出射线数据
    interface.export_ray("output.ray");
    
    return 0;
}
```

### 1.2 从 ENV 文件加载

```cpp
#include "bhc_interface.h"

int main() {
    bhc_interface interface;
    
    // 从 ENV 文件加载参数
    interface.from_env("MunkB_Ray.env");
    
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // 执行计算
    interface.runRay();
    
    // 导出结果
    interface.export_ray("MunkB_Ray.ray");
    
    return 0;
}
```

### 1.3 手动配置参数

```cpp
#include "bhc_interface.h"

int main() {
    bhc_interface interface;
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // 设置频率
    interface.set_Freq(50.0);  // 50Hz
    
    // 设置运行模式为射线追踪
    interface.set_RunMode(Run_Mode::MODE_R_Ray);
    
    // 设置波束类型
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    
    // 设置角度范围：-20°到20°，发射50条声线
    interface.set_Angle(-20.0, 20.0, 50);
    
    // 设置声源深度
    VectorXd sz(1);
    sz << 100.0;  // 100m
    interface.set_Sz(sz);
    
    // 设置声速剖面
    SSP_1D ssp;
    ssp.z = VectorXd::LinSpaced(5, 0, 5000);
    ssp.alphaR.resize(5);
    ssp.alphaR << 1500.0, 1495.0, 1485.0, 1490.0, 1520.0;
    ssp.rho = VectorXd::Constant(5, 1.0);
    ssp.alphaI = VectorXd::Zero(5);
    ssp.betaR = VectorXd::Zero(5);
    ssp.betaI = VectorXd::Zero(5);
    interface.set_SSP_1D(ssp);
    
    // 设置边界条件
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_BottomLine(5000.0, 1600.0, 0.0, 0.0, 0.0, 1.8);
    
    // 设置计算范围
    interface.set_Box(10000.0f, 5000.0f);
    
    // 执行计算
    interface.runRay();
    
    // 导出结果
    interface.export_ray("custom_ray.ray");
    
    return 0;
}
```

---

## 2. 传播损失计算

### 2.1 相干传播损失

```cpp
#include "bhc_interface.h"

int main() {
    bhc_interface interface;
    ThreadPool pool(8);
    interface.setThreadPool(pool);
    
    // 设置基本参数
    interface.set_Freq(100.0);
    interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    
    // 设置角度：-20°到20°，200条声线
    interface.set_Angle(-20.0, 20.0, 200);
    
    // 设置声源和接收位置
    interface.set_Sz(VectorXd::Constant(1, 100.0));      // 单声源，深度100m
    interface.set_Rr(0.0, 10000.0, 101, true);          // 接收距离：0-10km
    interface.set_Rz(0.0, 500.0, 51);                   // 接收深度：0-500m
    
    // 设置声速剖面（Munk剖面）
    SSP_1D ssp;
    ssp.z = VectorXd::LinSpaced(101, 0, 5000);
    ssp.alphaR.resize(101);
    for (int i = 0; i < 101; i++) {
        double z = ssp.z(i);
        // Munk剖面公式
        ssp.alphaR(i) = 1500.0 * (1.0 + 0.0057 * (z - 1300.0) / 1300.0 * 
            (1.0 - exp(-(z - 1300.0) / 650.0)));
    }
    ssp.rho = VectorXd::Constant(101, 1.0);
    ssp.alphaI = VectorXd::Zero(101);
    ssp.betaR = VectorXd::Zero(101);
    ssp.betaI = VectorXd::Zero(101);
    interface.set_SSP_1D(ssp);
    
    // 设置边界
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_BottomLine(5000.0, 1600.0, 0.0, 0.0, 0.0, 1.8);
    
    // 执行计算
    interface.run();
    
    // 导出传播损失
    interface.export_tlt("coherent_tl.tlt");
    
    // 也可以导出声压场
    interface.export_Pressure("pressure.dat");
    
    return 0;
}
```

### 2.2 非相干传播损失

```cpp
bhc_interface interface;
ThreadPool pool(8);
interface.setThreadPool(pool);

// 设置为非相干模式
interface.set_RunMode(Run_Mode::MODE_I_Incoherent_TL);

// ... 其他参数配置同上 ...

interface.run();
interface.export_tlt("incoherent_tl.tlt");
```

### 2.3 获取计算结果

```cpp
// 执行计算后，获取声场数据
Field_output tl = interface.get_U_AllSources();

// 访问数据
std::cout << "Frequency: " << tl.freq << " Hz" << std::endl;
std::cout << "Source count: " << tl.source_num << std::endl;
std::cout << "Range count: " << tl.range_num << std::endl;
std::cout << "Depth count: " << tl.depth_num << std::endl;

// 计算传播损失（dB）
int srcIdx = 0;  // 第一个声源
for (int ir = 0; ir < tl.range_num; ir++) {
    for (int iz = 0; iz < tl.depth_num; iz++) {
        int idx = srcIdx * tl.range_num * tl.depth_num + ir * tl.depth_num + iz;
        std::complex<float> pressure = tl.Data[idx];
        float tl_db = -20.0f * std::log10(std::abs(pressure) + 1e-10f);
        // 使用 TL 值...
    }
}
```

---

## 3. 到达结构计算

### 3.1 基本示例

```cpp
#include "bhc_interface.h"

int main() {
    bhc_interface interface;
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // 从配置加载
    interface.from_json("arrivals_config.json");
    
    // 设置运行模式
    interface.set_RunMode(Run_Mode::MODE_A_Arrivals);
    
    // 执行计算
    interface.run();
    
    // 导出到达信息
    interface.export_Arrivals("arrivals.arr");
    
    // 获取到达信息
    ArrInfo arrivals = interface.get_Arrivals();
    
    // 分析到达结构
    for (int iSrc = 0; iSrc < 1; iSrc++) {
        std::cout << "Source " << iSrc << " arrivals:" << std::endl;
        for (int iArr = 0; iArr < arrivals.NArr(iSrc); iArr++) {
            Arrival& arr = arrivals.Arr[iSrc * arrivals.MaxNArr + iArr];
            std::cout << "  Arrival " << iArr << ": "
                      << "delay=" << arr.delay.real() << "s, "
                      << "amplitude=" << arr.A << ", "
                      << "top bounces=" << arr.NTopBnc << ", "
                      << "bottom bounces=" << arr.NBotBnc
                      << std::endl;
        }
    }
    
    return 0;
}
```

---

## 4. 特征声线计算

```cpp
#include "bhc_interface.h"

int main() {
    bhc_interface interface;
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // 配置参数
    interface.set_Freq(100.0);
    interface.set_RunMode(Run_Mode::MODE_E_EigenRay);
    
    // 设置声源和接收位置
    interface.set_Sz(VectorXd::Constant(1, 100.0));
    
    // 特征声线需要精确的接收位置
    VectorXd rz(1), rr(1);
    rz << 50.0;   // 接收深度 50m
    rr << 5000.0; // 接收距离 5km
    interface.set_Rz(rz);
    interface.set_Rr(rr, true);
    
    // ... 设置其他参数 ...
    
    // 执行计算
    interface.run();
    
    // 导出特征声线
    interface.export_eigenray("eigenray.eigen");
    
    return 0;
}
```

---

## 5. 多声源/多频率计算

### 5.1 多声源

```cpp
bhc_interface interface;
ThreadPool pool(8);
interface.setThreadPool(pool);

// 多个声源深度
VectorXd sz(5);
sz << 50.0, 100.0, 150.0, 200.0, 250.0;
interface.set_Sz(sz);

// ... 其他配置 ...

interface.run();

// 获取每个声源的结果
for (int i = 0; i < 5; i++) {
    Field_output tl = interface.get_U(i);
    // 处理第 i 个声源的声场...
}
```

### 5.2 多频率

```cpp
bhc_interface interface;
ThreadPool pool(8);
interface.setThreadPool(pool);

// 多频率配置
VectorXd freqs(3);
freqs << 50.0, 100.0, 200.0;
interface.set_freqvec(freqs);

// ... 其他配置 ...

// 需要分别执行每个频率的计算
// （当前版本可能需要创建多个接口实例）
```

---

## 6. 带地形计算

```cpp
#include "bhc_interface.h"

int main() {
    bhc_interface interface;
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // ... 基本参数设置 ...
    
    // 设置海底地形（斜坡）
    std::vector<Vector2d> btyPts = {
        {0.0, 5000.0},       // 距离0m，深度5000m
        {5000.0, 4500.0},    // 距离5km，深度4500m
        {10000.0, 4000.0}    // 距离10km，深度4000m
    };
    interface.set_BTY(btyPts, bdryType_Mode::MODE_LS_Curve_Short);
    
    // 设置海面地形（可选）
    std::vector<Vector2d> atiPts = {
        {0.0, 0.0},
        {5000.0, 10.0},      // 波浪起伏
        {10000.0, 0.0}
    };
    interface.set_ATI(atiPts, bdryType_Mode::MODE_LS_Curve_Short);
    
    // 执行计算
    interface.run();
    
    // 导出结果
    interface.export_tlt("terrain_tl.tlt");
    
    return 0;
}
```

---

## 7. 振速计算

```cpp
bhc_interface interface;
ThreadPool pool(4);
interface.setThreadPool(pool);

// 启用振速计算
interface.set_Velocity_enable(true);

// ... 其他参数配置 ...

interface.run();

// 获取声压和振速
Field_output pressure = interface.get_U_AllSources();
Field_output vVelocity = interface.get_V_AllSources();  // 垂直振速
Field_output hVelocity = interface.get_H_AllSources();  // 水平振速

// 导出振速数据
interface.export_Vertical_Velocity("v_velocity.dat");
interface.export_Horizontal_Velocity("h_velocity.dat");
```

---

## 8. 命令行使用

### 8.1 基本用法

```bash
# JSON 输入
./bellhopLY config.json -json

# ENV 输入
./bellhopLY MunkB_Coh.env -env
```

### 8.2 文件名处理

程序自动根据文件后缀识别输入类型：

```bash
# 自动识别 .json 后缀
./bellhopLY config.json

# 自动识别 .env 后缀
./bellhopLY config.env

# 无后缀时需要指定类型
./bellhopLY config -json
./bellhopLY config -env
```

---

## 9. 完整示例配置

### 9.1 完整 JSON 配置文件

```json
{
  "Title": "Complete Example",
  "Freq": {
    "freq": 100.0,
    "Nfreq": 1
  },
  "NumThreads": 8,
  "BeamType": {
    "type": "B",
    "widthType": "None",
    "curvatureType": "S",
    "shiftType": "N"
  },
  "RunType": "Coherent",
  "SourceType": "Point",
  "GridType": "Rectangular",
  "Angles": {
    "Start": -20.0,
    "End": 20.0,
    "Nalpha": 200,
    "isDeg": true
  },
  "Positions": {
    "Sz": [100.0],
    "Rz": {
      "Start": 0.0,
      "End": 500.0,
      "NRz": 51,
      "is_Linspace": true
    },
    "Rr": {
      "Start": 0.0,
      "End": 10000.0,
      "NRr": 101,
      "is_km": true,
      "is_Linspace": true
    }
  },
  "SSP": {
    "interpType": "cLinear",
    "attenUnit": "db_per_lambda",
    "Dim1": {
      "Depth": [0.0, 500.0, 1000.0, 1300.0, 2000.0, 3000.0, 5000.0],
      "C": [1508.0, 1500.0, 1486.0, 1485.0, 1490.0, 1505.0, 1530.0],
      "BetaR": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
      "AlphaI": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
      "BetaI": [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
      "Density": [1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0]
    }
  },
  "Boundary": {
    "Surface": {
      "type": "vacuum",
      "InputType": "None",
      "Shape": {"Distance": [], "Depth": []}
    },
    "Bottom": {
      "type": "halfspace",
      "halfspace": {
        "Depth": 5000.0,
        "AlphaR": 1600.0,
        "AlphaI": 0.0,
        "BetaR": 0.0,
        "BetaI": 0.0,
        "Density": 1.8
      },
      "InputType": "None",
      "Shape": {"Distance": [], "Depth": []}
    }
  }
}
```
