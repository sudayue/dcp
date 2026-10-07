# 声场 C++ SDK 使用说明

## 1. 交付与计算位置

SDK 3.0 为 `libdcp_acoustic.so.3`（符号版本 `DCP_ACOUSTIC_3`）、`include/dcp/acoustic/`、
共享 `include/dcp/environment/DatasetSelection.h` 和 CMake 配置，加载到调用方进程。
旧平铺请求及独立 mode 已删除，不提供兼容适配；版本 2 的 CMake 消费者查找会被拒绝。
HTTP v3、声学 protobuf v1 和线格式枚举值保持不变。
调用方读取本地环境数据并准备断面，所有 TL 求解通过 DCP 插件完成；首期没有本地求解开关。
默认实现标识 `dcp.acoustic_tl`，操作 `acoustic.tl.section`；Builtin/External 不改变调用协议。

当前实际验证为 Linux x86_64、GCC 15.2、C++17、`_GLIBCXX_USE_CXX11_ABI=1`。
最低系统库要求在发布包 package.json 中。C++ STL 类型属于公开 ABI，应使用兼容编译器/标准库。
aarch64 未实机验证，Windows 导出宏不构成 Windows 交付承诺。

## 2. 独立 CMake 消费

```cmake
cmake_minimum_required(VERSION 3.16)
project(acoustic_consumer LANGUAGES CXX)
find_package(DcpAcoustic 3 REQUIRED)
add_executable(acoustic_example AcousticExample.cpp)
target_link_libraries(acoustic_example PRIVATE dcp::acoustic)
```

```bash
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=/opt/dcp
cmake --build build
./build/acoustic_example http://127.0.0.1:8710 /path/to/sp_1.nc /path/to/GEBCO_2026.nc
```

完整可编译示例在安装包 examples/，仓库源文件为 [AcousticExample.cpp](../examples/acoustic/AcousticExample.cpp)。
消费者不需要源码树、Conan 缓存或 protobuf、NetCDF、Eigen 的开发头。

## 3. 最小 Calculate 调用

```cpp
#include <variant>
#include <dcp/acoustic/AcousticClient.h>

using namespace dcp::acoustic;
ClientOptions options;
options.endpoint = "http://127.0.0.1:8710";
AcousticClient client(options);
TlRequest request;
request.calculation.longitudeDeg = 150.0;
request.calculation.latitudeDeg = 30.0;
request.calculation.frequencyHz = 500.0;
request.calculation.sources = SingleSource{100.0};
request.calculation.bearingsDeg = {90.0};
request.calculation.maxRangeM = 5000.0;
request.calculation.rangeStepM = 500.0;
request.calculation.depthStepM = 200.0;
request.environment.soundSpeed.path = "/path/to/sp_1.nc";
request.environment.soundSpeed.datasetId = "selected-sound-speed";
request.environment.bathymetry.path = "/path/to/GEBCO_2026.nc";
request.environment.bathymetry.datasetId = "selected-bathymetry";
// 显式示例材料；应替换为实际场景已核对的参数。
request.environment.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}};
CalculateOutcome outcome = client.Calculate(request);
if (const auto* failure = std::get_if<CalculationError>(&outcome)) {
    // 根据 failure->code/message 和 jobs 的执行不确定性处理失败。
} else {
    const auto& result = std::get<TlResult>(outcome);
    // result.sections 的顺序与 bearingsDeg 一致；数组自有。
}
```

## 4. 数据、坐标与模式

| 内容 | 合同 |
|---|---|
| 距离/深度/步长 | m |
| 角度/频率 | 度/Hz |
| 直接声速 | m/s，显式 DirectSoundSpeed 布局的 sp_array 无 units 时也采用该单位 |
| 地形 elevation | m，负值为水下；准备层转换成正水深 |
| 底质 | 压缩/剪切速度 m/s，衰减 dB/波长，密度 g/cm³ |
| 输出 tlDb | dB，深度主序：depthIndex * rangeM.size() + rangeIndex |

环境支持 GEBCO、直接声速、WOA 温度、WOA 盐度四类读取；TL 首期要求直接声速和 GEBCO。
四种布局属于内部环境模块；公开 DatasetSelection 只含路径、标识、变量和时间选择，
声学准备明确建立 DirectSoundSpeed 和 GEBCO 两份规格，不根据文件名推断布局。
温盐可读取不表示已经提供温盐转声速公式。timeIndex 是实际记录索引，不自动推断月份。
局部读取保留缺测，再由声学准备处理声速尾部；顶层缺测、陆地/浅于 10 m、覆盖不足和源在水体外均失败。
数据 fingerprint 表示读取文件的稳定属性身份，不是全球文件内容的完整 SHA。

数值配置位于 request.calculation；sources 是 SingleSource、ActSources、MixSources 的互斥 variant。
SingleSource 使用 sourceDepthM；ActSources/MixSources 使用 transmitDepthM/receiveDepthM，
每个方位两个角色求解，逐点对 dB 算术平均。保留重复方位，不反转方位。
普通单源不应用声速观测；ACT/MIX 适用分支应用显式 observation，结果记录是否生效。
历史观测 l 的有效调用范围为 l × 1000 m；新接口 rangeScaleM 直接填已换算的米值。
垂直阵开启时沿用原相干计算；默认阵元间距 2.54 m，必须明确阵元数或深度，不隐式启用阵列。

返回 rangeM/depthM 是实际轴。原规则按 floor(extent/step)+1 个点均分端点，
请求步长未必等于实际相邻坐标差。不同方位水深不同，不能假定深度轴相同。
minTlDb 是真实最小值；displayMinTlDb 是原后处理显示阈值。
effectiveParameters 包含实际有效箱体、插值、模式、阵列及精度转换；provenance 保留实际数据来源。

## 5. 发布选择、任务和预算

ClientOptions 默认 pluginId 为 dcp.acoustic_tl。需要固定发布时给出精确 version/packageDigest。
未给精确发布时，目录中必须只有一个兼容在线发布；没有返回 ImplementationNotFound，多个返回 ImplementationAmbiguous。
不自动选择最新、不按同名能力替换实现。一次 Calculate 冻结发布，所有任务和结果回执都校验该发布。

| 客户端选项 | 默认 |
|---|---:|
| timeout / requestTimeout / pollInterval | 120 s / 5 s / 20 ms |
| maxInFlight | 4 |
| maxInputBytes | 16 MiB |
| maxBufferedInputBytes | 64 MiB |
| maxResultBytes | 256 MiB |

接收网格最多 2097152 点/角色，方位最多 64 个。按所选声速覆盖深度保守估计单角色字节数 B，
每角色增加 32 KiB 的来源、参数与告警预留后，总结果预留为 (任务数 + 4) × (B + 32 KiB)，覆盖全部已完成数组及顺序下载解码的临时副本。
每个下载还受该任务实际网格预留限制；maxResultBytes 是分配预留预算，不是进程 RSS 硬上限。
窗口并非单独的内存保证，准备、序列化、已下载和最终数组均需字节预算。
输入保留六份暂存合同；准备完成后检查当前逻辑数组字节数及来源预留，不承诺准备阶段分配前硬限制。
插件线程和阵元会扩大工作内存；独立的最大网格/最大射线/最大阵元通过不表示这些值可以同时组合。
各层可能更严格，最终以兼容的在线容量配置和本次预算同时满足为准。

内部使用 HTTP v3 Job：提交返回 202，状态与业务结果分别获取。
输出在接纳前预留，成功文件在完成发布后开始计算 TTL，容量不足拒绝新 Job，不提前淘汰有效成功结果。
SDK 及时下载并返回自有内存，Calculate 返回成功后无需依赖远端 TTL。
TlSection.warnings 返回本断面的实际修正，包括声速尾部填补、二维插值/阵列相干模式调整，
以及单源忽略观测；告警随任务和结果传输，配对角色的告警必须一致。
同一个 Job 的轮询不是重新计算；首期任何计算/不确定提交均不自动重试。

## 6. 线程、对象和失败

Calculate 阻塞调用；进度回调在调用线程串行执行，反映阶段/任务计数，不提供射线级精度。
返回后不再回调。用户回调异常转换为 CallbackFailed；std::bad_alloc 等系统异常传播。
同对象并发或回调重入返回 Busy，不同对象可以并发；活动调用期间不得销毁客户端或修改请求。
结果拥有数组，其生命周期不依赖客户端。SDK 不创建后台计算线程。

确定失败后停止新增派发，在剩余总期限内收敛已知在途；不返回部分 TL 成功。
CalculationError 保存首个失败、任务索引、原错误码、诊断和已知 jobs。
jobId 为空表示接纳回执未确认，requestId 仅用于关联，不提供幂等去重。
已验证的远端 Succeeded 状态即使结果过期或下载失败也保留；这两种失败不表示算法还在执行。
状态查询只发布完整有效快照，解析失败不会留下半更新状态。
executionMayContinue 为 true 时，排队/算法可能仍在执行，不能当成已经取消。
回调和同步文件 I/O 不能安全强制中断；网络等待仍受总期限和单请求期限约束。

## 7. 数值验收边界

18 组原单断面 TL、6 组地理采样和 21 个观测值可用 test/acoustic/reference/ReplayOriginal.py 重放。
ACT/MIX 的配对/逐点汇总、垂直阵、回调、窗口和正式 HTTP/RPC 由实际消费者覆盖。
这不表示已经运行完整旧 TaskClient/底质自动查询服务；当前没有底质文件，材料由调用方显式提供。
原 1D PCHIP 对照不能证明重复性，公开 SDK 的二维声速使用原 Quad；该限制不应写成已取得完整分支等价。
0..360 数据的经度 0 接缝映射首列，与旧映射 360 后夹末列的错误行为不同。
