# Bellhop射线追踪程序

## 简介
水声和其他学科类似，长期以来，我国在这个领域都处于追赶状态。在西方文艺复兴之后，资产阶级革命带来了新的制度、文化，推动了科学的研究。从开普勒到伽利略，再到牛顿，这些人都对物理规律进行了深入的研究。工业革命的兴起，推动了整个世界的发展。电子计算机的出现，使得我们能够更加高效地进行科学研究，为我们提供了新的工具和技术。可惜的时，这一切，我们似乎都是旁观者，甚至，大部分的民众都不知道他们的存在。新中国建立后，我们终于有能力，去参与，能动的改变这个世界。70年来，无数的先辈为了真理而奋斗。当然，也有一些挫折和曲折。随着近40年我国综合国力的迅速提升，教育质量越来越高，不断的更新迭代下，21世纪的高质量人才井喷式的出现。我们希望科学是大众的、应用的，是每个人都能接触到的，是具有重大意义的。科学的发展需要你我，我们的重要性会一直被证明，这是属于“庶民的胜利“。”一万年太久，只争朝夕”，希望我们能够继续前行，突破外界和自我的束缚，在科学的大海中遨游。

尽管说了这么多，我们仍然要向先进的科学家学习，感谢《computational ocean acoustic》、《水声学原理》等书籍，以及acoustic toolbox和bellhop-cuda的开源代码，让我们学习到射线声学的理论和实践方法，我们十分看重并且赞同知识的传播和共享。

射线理论是波动方程的重要解法，它适用于深海高频环境，在水平变化条件下的适用性强，射线本身是波动方程的解，但却像“波粒二象性”的粒子学说一样，拥有一些类似于粒子的特性，更容易被大众所理解和应用。在求解声场时域解，或者说海洋中声源的脉冲响应时，它更是一种高效、可解释性好的方法，在海洋声学中有着广泛的应用。

本项目是一个基于Bellhop的射线追踪程序，它的前身是bellhopcpp，由qp在2024年3-6月份基于bellhop fortran版本（acoustic toolbox 的开源版本），借助chatgpt翻译为c++版本，后面经过大量调试后保证了版本的稳定性，并与bellhop fortran对比，控制了与bellhop fortran版本的计算差异。但是bellhopcpp是纯翻译的c++代码，没有做数据结构和算法优化，也没有做多线程并行。在gitee上开源12个月后，经过ly之手（ly之前对c++代码比较熟悉，也做过许多与bellhop相关的项目，他在数据库、数据结构、c++算法、并行化的造诣比较深），参考了bellhop-cuda，并结合了Eigen库进行矩阵运算和声线并行化处理，实现了稳定、快速的bellhopLY方法。ly还将目前较常用的json格式作为bellhopLY的输入，并留有python的接口，直接将参数从内存上传递，避免的磁盘读写导致计算变慢，让该算法能够更容易被调用，让其具有与现代化的科研和工程接轨的能力。鉴于ly对该算法的巨大贡献，我们将这个算法命令为bellhopLY。好了，这就是bellhopLY的故事，让我们一起来使用它吧！

## 目录结构
```
bellhopLY/
├── CMakeLists.txt       # CMake 构建脚本
├── main.cpp             # 项目主入口文件
├── eigen/               # Eigen 库目录，用于矩阵和向量运算
├── src/
│   ├── algorithm/       # 存放算法相关的 C++ 源文件
│   ├── module/          # 存放项目模块相关的 C++ 源文件和头文件
│   └── util/            # 存放工具函数相关的 C++ 源文件
├── include/             # 存放项目公共头文件（如有）
├── for_test/            # 存放测试相关的 C++ 源文件
└── out/                 # 构建输出目录，包含可执行文件和静态库
```

## 代码功能概述

### 射线追踪设置
在`bellhopLY-main/for_test/test_run.cpp`文件中，`gulf_Raytrace`函数展示了如何进行射线追踪的设置：
```cpp
void gulf_Raytrace(){
    int Numthreads = 5;
    ThreadPool threadPool(Numthreads);
    bellhop_interface interface;
    std::string filename = "test8.ray";

    interface.init();
    interface.setNumThreads(Numthreads);
    interface.set_Freq(50);
    // 设置其他参数...
    interface.setup();
    interface.runRay();
    interface.export_ray(filename);
}
```
该函数设置了线程数、频率、声速剖面等参数，并执行射线追踪，最后将结果导出到文件中。

### 射线初始化
`bellhopLY-main/trace.cpp`文件中的`RayInit`函数用于初始化射线：
```cpp
bool RayInit(RayID &rInit,Vector2d &xs,Ray2DPoint &point0,Vector2d &gradc,double &rho,
    int &IsegTop,int &IsegBot,
    Vector2d &rTopSeg,Vector2d &rBotSeg,
    Vector2d &dEndTop, Vector2d &dEndBot,
    double &DistBegTop, double &DistBegBot,
    const parameters &params)
{
    // 初始化射线相关参数...
    return true;
}
```
该函数根据输入的参数初始化射线的位置、角度、速度梯度等信息。

### 射线更新和终止判断
`RayUpdate`函数用于更新射线的状态，`RayTerminate`函数用于判断射线是否终止：
```cpp
bool RayUpdate(Ray2DPoint &oldPoint, Ray2DPoint &newPoint, Ray2DPoint &new_newPoint,Vector2d &gradc,
    int &IsegTop,int &IsegBot,
    Vector2d &rTopSeg,Vector2d &rBotSeg,
    Vector2d &dEndTop, Vector2d &dEndBot,
    double &DistBegTop, double &DistBegBot,
    double &DistEndTop, double &DistEndBot,
    int &iSegz, int &iSegr,
    bool &isTopRefl, bool &isBotRefl,
    const parameters &params)
{
    // 更新射线状态...
    return (isBotRefl||isTopRefl);
}

bool RayTerminate(Ray2DPoint &Point, int &Nsteps,int is, 
    double &DistBegTop, double &DistEndTop, double &DistBegBot, double &DistEndBot,
    const parameters &params)
{
    // 判断射线是否终止...
    return false;
}
```

### 输入参数设置
`bellhopLY-main/module/input_Beam.hpp`文件中的`input_Beam`类提供了一系列设置输入参数的方法：
```cpp
class input_Beam : public paramsBase {
public:
    // 设置射线类型
    void setBeamType(parameters &params, Beam_Mode::Beam_Type type) {
        auto &Beam = params.Beam;
        Beam->BeamType.setBeamType(type);
    }
    // 其他设置方法...
};
```

## 性能测试
`eigen/bench`目录下包含了一系列性能测试工具和基准测试：
- `bench_multi_compilers.sh`：可以在一组不同的编译器/编译器选项上运行基准测试。
- `perf_monitoring`目录下包含了各种矩阵运算的性能测试代码，如`gemm.cpp`、`gemv.cpp`等。


## 功能特性
- 提供环境参数(env)和JSON格式的输入输出接口
- 支持多线程并发处理
- 包含完整的声线追踪和声场计算功能

## 使用方法

### 环境变量接口
```cpp
// 获取环境参数
double depth = getDepth();  // 获取深度
double angle = getAngle();  // 获取角度

// 设置环境参数 
setDepth(10.0);  // 设置深度
setAngle(30.0);  // 设置角度
```
### JSON格式接口
```cpp
// 从JSON读取配置
bhc_json config = loadConfig("input.json");
json_to_angles(config);    // 设置角度参数
json_to_positions(config); // 设置位置参数
json_to_ssp(config);       // 设置声速剖面

// 将当前配置写入JSON
bhc_json output;
angles_to_json(output);    // 导出角度参数
positions_to_json(output); // 导出位置参数
ssp_to_json(output);       // 导出声速剖面
saveConfig("output.json", output);
```
### 多线程支持
```cpp
// 启用多线程计算
setThreadCount(4);  // 设置使用4个线程

// 执行计算
runCalculation();    // 自动使用配置的线程数
```
### 示例代码
```cpp
#include "bellhopcpp.h"

int main() {
    // 初始化
    bhc_interface model;
    
    // 设置环境参数
    model.setDepth(100.0);
    model.setAngle(0, 30, 10);  // 0-30度，10条声线
    
    // 从JSON加载配置
    model.loadFromJSON("config.json");
    
    // 运行计算
    model.run();
    
    // 保存结果
    model.saveToJSON("result.json");
    
    return 0;
}
```
### 环境准备
确保你已经安装了C++编译器和Eigen库。

### 编译代码
在项目根目录下，使用以下命令编译代码：
```sh
mkdir build
cd build
cmake ..
make
```

### 运行程序
编译成功后，运行生成的可执行文件：
```sh
./bellhopLY MunkB_Coh.env -env
./bellhopLY MunkB_Coh.env.json -json
```


## 注意事项
- 本程序使用了Eigen库进行矩阵运算，请确保你的系统中已经正确安装了Eigen库。
- 在修改代码时，请遵循代码的结构和注释，避免引入错误。

## 贡献
如果你对本项目有任何建议或改进，欢迎提交Pull Request或提出Issue。

## 许可证
本项目遵循[MIT]许可证。


## 附录1 测试
TODO
测试主要是bellhopLY与bellhop fortran版本的各种条件下的对比，包括射线精度对比、声压对比、传播损失对比、速度对比，前三个对比是精度对比，后面一个则是使用时我们所关心的速度对比。
这部分测试的主要工作预期在6月底完成。

