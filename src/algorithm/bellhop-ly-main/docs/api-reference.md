# API 参考

本文档提供 BellhopLY 核心接口的完整参考，包括 `bhc_interface` 类的所有方法、线程池使用和核心数据结构。

## 1. bhc_interface 类

`bhc_interface` 是 BellhopLY 的核心接口类，提供完整的参数设置、计算执行和结果获取功能。

### 1.1 构造函数

```cpp
// 默认构造
bhc_interface();

// 带线程池构造
bhc_interface(ThreadPool& pool);
```

**示例**：
```cpp
// 方式1：默认构造后设置线程池
bhc_interface interface;
ThreadPool pool(4);
interface.setThreadPool(pool);

// 方式2：构造时传入线程池
ThreadPool pool(4);
bhc_interface interface(pool);
```

### 1.2 参数设置方法

#### 频率设置

```cpp
void set_Freq(double freq);           // 设置单一频率（Hz）
void set_freqvec(VectorXd freqvec);   // 设置频率向量（多频率计算）
```

**示例**：
```cpp
// 单频率
interface.set_Freq(100.0);  // 100Hz

// 多频率
VectorXd freqs(3);
freqs << 50.0, 100.0, 200.0;
interface.set_freqvec(freqs);
```

#### 角度设置

```cpp
void set_Angle(const VectorXd &angles_in);                              // 直接设置角度数组
void set_Angle(const double &start, const double &end, const int &Nalpha);  // 等间距角度
```

**示例**：
```cpp
// 等间距角度：-20°到20°，100条声线
interface.set_Angle(-20.0, 20.0, 100);

// 自定义角度数组
VectorXd angles(5);
angles << -15.0, -5.0, 0.0, 5.0, 15.0;
interface.set_Angle(angles);
```

#### 声源与接收位置

```cpp
// 声源深度
void set_Sz(const VectorXd &Sz);                                         // 直接设置深度数组
void set_Sz(const double &start, const double &end, const int &NSz);    // 等间距深度

// 接收距离
void set_Rr(const VectorXd &Rr, bool is_km);                             // 直接设置距离数组
void set_Rr(const double &start, const double &end, const int &NRr, bool is_km);  // 等间距

// 接收深度
void set_Rz(const VectorXd &Rz);                                         // 直接设置深度数组
void set_Rz(const double &start, const double &end, const int &NRz);    // 等间距深度
```

**参数说明**：
- `is_km`：距离单位是否为千米，`true` 表示 km，`false` 表示 m

**示例**：
```cpp
// 单声源深度
VectorXd sz(1);
sz << 100.0;
interface.set_Sz(sz);  // 声源深度100m

// 等间距接收距离（0-10km，101点）
interface.set_Rr(0.0, 10000.0, 101, true);

// 等间距接收深度（0-500m，51点）
interface.set_Rz(0.0, 500.0, 51);
```

#### 声速剖面（SSP）设置

```cpp
void set_SSP_1D(SSP_1D &ssp);        // 设置一维声速剖面
void set_SSP_2D(SSP_2D &ssp);        // 设置二维声速剖面
void set_SSP_mode(SSP_Mode mode);    // 设置插值模式
void set_AttenUnit(Atten_Mode mode); // 设置衰减单位
```

**示例**：
```cpp
SSP_1D ssp;
ssp.z = VectorXd::LinSpaced(5, 0, 5000);       // 深度：0-5000m
ssp.alphaR = VectorXd::Constant(5, 1500.0);    // 声速：1500m/s
ssp.rho = VectorXd::Constant(5, 1.0);          // 密度：1.0 g/cm³
ssp.alphaI = VectorXd::Zero(5);                // 衰减：0
ssp.betaR = VectorXd::Zero(5);
ssp.betaI = VectorXd::Zero(5);

interface.set_SSP_1D(ssp);
interface.set_SSP_mode(SSP_Mode::MODE_C_cLinear);
```

#### 边界条件设置

```cpp
void set_surface_Type(BC_Mode bc);              // 设置表面边界类型
void set_bottom_Type(BC_Mode bc);               // 设置底部边界类型
void set_BottomLine(double zTemp, double alphaR, double alphaI, 
                   double betaR, double betaI, double rho);  // 设置底部半空间
void set_SurfaceLine(double zTemp, double alphaR, double alphaI,
                    double betaR, double betaI, double rho); // 设置表面半空间
void set_Surface_Grain(double zTemp, double Mz);   // 设置表面粒子边界
void set_Bottom_Grain(double zTemp, double Mz);    // 设置底部粒子边界
```

**半空间参数说明**：
- `zTemp`：深度（m）
- `alphaR`：纵波声速（m/s）
- `alphaI`：纵波衰减系数
- `betaR`：横波声速（m/s）
- `betaI`：横波衰减系数
- `rho`：密度（g/cm³）

**示例**：
```cpp
// 真空海面
interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);

// 半空间海底：深度5000m，纵波声速1600m/s，密度1.8
interface.set_BottomLine(5000.0, 1600.0, 0.0, 0.0, 0.0, 1.8);
```

#### 地形配置（ATI/BTY）

```cpp
void set_ATI(const std::vector<Vector2d> &atiPts, const bdryType_Mode &atiType);
void set_ATI(const std::vector<Vector2d> &atiPts, const std::vector<HSInfo2> &atiHS, const bdryType_Mode &atiType);
void set_BTY(const std::vector<Vector2d> &btyPts, const bdryType_Mode &btyType);
void set_BTY(const std::vector<Vector2d> &btyPts, const std::vector<HSInfo2> &btyHS, const bdryType_Mode &btyType);
```

**示例**：
```cpp
// 海底地形
std::vector<Vector2d> btyPts = {
    {0.0, 5000.0},      // 距离0m，深度5000m
    {1000.0, 4800.0},   // 距离1km，深度4800m
    {2000.0, 5000.0}    // 距离2km，深度5000m
};
interface.set_BTY(btyPts, bdryType_Mode::MODE_LS_Curve_Short);
```

#### 波束参数设置

```cpp
void set_BeamType(Beam_Mode::Beam_Type type);                        // 射线类型
void set_BeamShiftType(Beam_Mode::Beam_Shift_Type type);             // 位移类型
void set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type type);     // 曲率类型
void set_BeamWidthType(Beam_Mode::Beam_Width_Type type);             // 波束宽度类型
void set_GridType(Grid_Mode type);                                   // 网格类型
void set_Box(float r, float z);                                      // 计算范围
void set_Deltas(float deltas);                                       // 步长
void set_SourceType(Source_Mode type);                               // 声源类型
void set_RunMode(Run_Mode mode);                                     // 运行模式
void set_Velocity_enable(bool is_Velocity);                          // 是否计算振速
```

**示例**：
```cpp
interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
interface.set_Box(10000.0f, 5000.0f);  // 距离10km，深度5km
interface.set_Velocity_enable(true);   // 计算振速
```

#### 线程配置

```cpp
void setNumThreads(int numThreads);       // 设置线程数
void setThreadPool(ThreadPool& pool);     // 设置线程池
int getNumThreads() const;                // 获取线程数
```

### 1.3 执行方法

```cpp
void run();              // 主执行方法（根据 RunMode 自动选择）
void runRay();           // 仅执行射线追踪
void runArrivals();      // 计算到达结构
void runField();         // 计算声场（传播损失）
void runEigenRay();      // 计算特征声线
void clearResults();     // 清空计算结果
```

### 1.4 结果获取方法

#### 声场数据

```cpp
// Field_output 结构返回（支持深拷贝控制）
Field_output get_U(int srcIndex, bool is_deep_copy=true);       // 单声源声压
Field_output get_V(int srcIndex, bool is_deep_copy=true);       // 单声源垂直振速
Field_output get_H(int srcIndex, bool is_deep_copy=true);       // 单声源水平振速
Field_output get_U_AllSources(bool is_deep_copy=true);          // 全部声源声压
Field_output get_V_AllSources(bool is_deep_copy=true);          // 全部声源垂直振速
Field_output get_H_AllSources(bool is_deep_copy=true);          // 全部声源水平振速

// 原始指针访问（浅拷贝，性能更高）
std::complex<float> *get_u(int srcIndex);
std::complex<float> *get_v(int srcIndex);
std::complex<float> *get_h(int srcIndex);
std::complex<float> *get_u_AllSources();
std::complex<float> *get_v_AllSources();
std::complex<float> *get_h_AllSources();
```

#### 射线与到达信息

```cpp
RayInfo get_RayInfo();      // 获取射线信息
ArrInfo get_Arrivals();     // 获取到达信息
```

#### 参数访问

```cpp
parameters &getParams();                    // 获取参数（可修改）
parameters getParams_Copy();                // 获取参数副本
const parameters& getParams_const();        // 获取参数（只读）
bhc_output &getOutput();                    // 获取输出（可修改）
bhc_output getOutput_Copy();                // 获取输出副本
const bhc_output& getOutput_const();        // 获取输出（只读）
```

### 1.5 文件输入输出

```cpp
// 输入
void from_json(const std::string& jsonPath);  // 从 JSON 文件加载参数
void from_env(const std::string& envPath);    // 从 ENV 文件加载参数

// 输出
void to_json(const std::string& jsonPath) const;  // 参数导出为 JSON
void export_result(std::string filename);          // 导出结果
void export_ray(std::string filename);             // 导出射线数据
void export_Pressure(std::string filename);        // 导出声压场
void export_Pressure2shd(std::string filename);    // 导出 .shd 格式
void export_tlt(std::string filename);             // 导出传播损失
void export_Horizontal_Velocity(std::string filename);  // 导出水平振速
void export_Vertical_Velocity(std::string filename);    // 导出垂直振速
void export_Arrivals(std::string filename);        // 导出到达信息
void export_eigenray(std::string filename);        // 导出特征声线
```

---

## 2. ThreadPool 线程池

BellhopLY 使用自定义线程池实现并行计算。

### 2.1 类定义

```cpp
class ThreadPool {
public:
    ThreadPool(size_t threads);                           // 构造，指定线程数
    ~ThreadPool();                                        // 析构
    
    template<class F, class... Args>
    auto enqueue(F&& f, Args&&... args)                   // 提交任务
        -> std::future<typename std::result_of<F(Args...)>::type>;
    
    void wait_completion();                               // 等待所有任务完成
};
```

### 2.2 使用示例

```cpp
// 创建线程池
ThreadPool pool(4);  // 4 个工作线程

// 提交任务并获取 future
auto future = pool.enqueue([]{ 
    // 任务代码
    return 42; 
});

// 获取结果
int result = future.get();

// 等待所有任务完成
pool.wait_completion();
```

---

## 3. 核心数据结构

### 3.1 parameters（输入参数）

```cpp
struct parameters {
    std::string Title;                      // 标题
    FreqInfo* freqinfo;                     // 频率信息
    int NMedia;                             // 媒质数
    Position* Pos;                          // 收发位置
    BeamStructure* Beam;                    // 波束参数
    SSPStructure* SSP;                      // 声速剖面
    AnglesStructure* Angles;                // 角度参数
    BdryType* Bdry;                         // 边界参数
    Matrix<BdryPt, 1, Dynamic> Top, Bot;    // 边界形状
    int NatiPts;                            // 顶部边界点数
    int NbtyPts;                            // 底部边界点数
    ReflectionCoefInfo ReflectionCoef;      // 反射系数
    SrcBmPat* SBP;                          // 声源指向性
    Atten_Mode AttenUnit;                   // 衰减单位
    bool is_Velocity;                       // 是否计算振速
};
```

### 3.2 bhc_output（输出结果）

```cpp
struct bhc_output {
    RayInfo rayInfo;                        // 射线信息
    std::complex<float> *u_AllSources;      // 声压数据
    std::complex<float> *v_AllSources;      // 垂直振速
    std::complex<float> *h_AllSources;      // 水平振速
    ArrInfo arrInfo;                        // 到达信息
    EigenInfo eigenInfo;                    // 特征声线信息
    int Bounce_Ray_Count;                   // 反弹射线计数
};
```

### 3.3 Field_output（声场输出）

```cpp
struct Field_output {
    float freq;                             // 频率
    int source_num;                         // 声源数量
    int range_num;                          // 距离网格数
    int depth_num;                          // 深度网格数
    std::complex<float>* Data;              // 场数据
    bool isDeepCopy;                        // 是否深拷贝
    
    // 方法
    void create(float freq, int source_num, int range_num, int depth_num, 
                std::complex<float>* data, bool is_deep_copy = true);
    void clear();
};
```

### 3.4 SSP_1D / SSP_2D（声速剖面）

```cpp
struct SSP_1D {
    VectorXd z;          // 深度数组（m）
    VectorXd rho;        // 密度数组（g/cm³）
    VectorXd alphaR;     // 纵波声速（m/s）
    VectorXd alphaI;     // 纵波衰减
    VectorXd betaR;      // 横波声速（m/s）
    VectorXd betaI;      // 横波衰减
};

struct SSP_2D {
    MatrixXd cMat;       // 声速矩阵（距离×深度）
    VectorXd z;          // 深度数组
    VectorXd rList;      // 距离数组
};
```

### 3.5 RayInfo / RayResult（射线信息）

```cpp
struct RayResult {
    Ray2DPoint *Ray;         // 射线点数组
    double SrcDeclAngle;     // 声源方位角
    int Nsteps;              // 步数
};

struct RayInfo {
    RayResult *rayResult;    // 射线结果数组
    Ray2DPoint *RayMem;      // 连续内存存储
    int RayPointCount;       // 总点数
    int NRays;               // 射线数
    int MaxPointsPerRay;     // 每射线最大点数
};
```

### 3.6 ArrInfo / Arrival（到达信息）

```cpp
struct Arrival {
    int NTopBnc;                 // 碰顶次数
    int NBotBnc;                 // 碰底次数
    float SrcDeclAngle;          // 声源掠射角
    float SrcAzimAngle;          // 声源方位角
    float RcvrDeclAngle;         // 接收器掠射角
    float RcvrAzimAngle;         // 接收器方位角
    float A;                     // 幅度
    float Phase;                 // 相位
    std::complex<double> delay;  // 时延
};

struct ArrInfo {
    VectorXi NArr;               // 到达声线数数组
    Arrival *Arr;                // 到达数据
    VectorXi MaxNPerSource;      // 每声源最大到达数
    int MaxNArr;                 // 最大到达结构数
};
```
