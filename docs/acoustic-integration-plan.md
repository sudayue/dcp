# DCP 声场 SDK、内置插件与统一插件框架实施计划

> 历史记录：以下P0—P9描述2.x阶段。4.0已移除客户端SDK与acoustic_tl；当前入口及合同见
> [architecture.md](architecture.md)、[reference.md](reference.md)和[4.0实施记录](remediation/platform-4.0-functional.md)。
> 以下“当前”均指该阶段快照，不作为4.0的构建、部署命令或完成证据。

- 编制日期：2026-10-02。
- 文档状态：P0—P9 源码实现和本机验证已完成；阶段证据见第 17 节，最终结果与边界见 verification.md。
- 当前交付范围：完成 P0—P9 的源码、SDK、插件、协议、测试、打包和安装消费验证；生产部署与发布仍按明确授权的交付流程执行。
- DCP 核对基线：HEAD 为 2d6adee3906e071dfef2a4d65c7d15d0a70821fe，VERSION 为 2.2.0。
- 2026-10-02 的前期回退记录见 17.6；此后用户启动“完成所有实施计划”，当前工作区包含该目标的实施改动。
  data/、Global 和生产静态库保持原状；当前实施与验证状态见 17.9 和 docs/verification.md。
- 目标平台：Linux x86_64、aarch64；C++17、CMake 3.16+、Ninja、Conan 2。
- 本文件替换此前采用 IPlugin 动态库、复合 PluginKey、JSON/Base64 和同步 HTTP 派发的旧稿。
- P0—P9 的目标源码、协议、SDK 和组件工具已经落实；阶段过程保留为历史证据。
  容量采用分别测量的 profile，验证边界和最终门禁结果以 docs/verification.md 为准。

## 目录

1. 目标、非目标与设计决策
2. 当前代码事实和数值基线
3. 模块划分与执行流程
4. 目标源码目录及文件责任
5. 插件身份、目录与版本选择
6. 统一插件执行接口与生命周期
7. HTTP、RPC 与二进制业务协议
8. Job、结果存储与容量预算
9. 声场 SDK 的公开接口
10. 断面任务、结果和汇总规则
11. 环境数据读取与准备
12. 声场求解核心迁移
13. CMake、依赖与模块使用
14. 配置、打包、安装与运维
15. 分阶段实施计划
16. 验证矩阵与执行命令
17. 风险、待确认项与测量项
18. 完成交付检查表

## 1 目标、非目标与设计决策

### 1.1 交付目标

交付一个加载在调用方进程内的 C++ 声场 SDK，通过 DCP 执行 Global
ScjsExeNew 的目标 TL 计算流程；同时把该流程的求解核心提取为可复用本地库，
由新的内置声场插件使用。

| 交付物 | 形式 | 责任 |
|---|---|---|
| 声场 SDK | 公开头文件、libdcp_acoustic.so、CMake 导入配置、示例 | 环境准备、任务拆分、远程调用、结果汇总 |
| 内置声场插件 | dcp_acoustic_tl 独立可执行程序及运行配置 | 单断面任务、TL 求解、实际网格 |
| 外部 Model 接入 | dcp_model 独立可执行程序及运行配置 | 接入既定 model_info.json + lib/ 包格式 |
| 通用插件框架 | 仓库内部静态库和 C++ 执行接口 | 注册、心跳、RPC、容量、期限与生命周期 |
| 环境与声场模块 | 仓库内部可复用 C++ 库 | 数据读取、声学准备、求解、编解码 |
| 验收材料 | 对照样本、测量报告、安装消费测试 | 证明数值、协议、生命周期和发布行为 |

SDK 首期只通过 DCP 完成计算。本地求解库先供插件与数值测试使用。

### 1.2 本版采用的设计

| 编号 | 决策 |
|---|---|
| D01 | 源码分为 src/platform、src/modules、src/plugins、src/sdk；公开 SDK 头位于 include/dcp/acoustic |
| D02 | environment 与 acoustic 是 modules 下同级业务模块 |
| D03 | 通用插件运行框架位于 platform/plugin；具体插件位于 plugins/Builtin 与 plugins/External |
| D04 | External 下保留 Model 二级目录；Model 是必须支持的正式接入能力 |
| D05 | 每个内置插件有独立目录、Main 和可执行程序；共享 PluginHostApp 等运行框架 |
| D06 | Worker 不加载算法动态库、不扫描算法目录、不启动插件进程 |
| D07 | Builtin 与 External 使用同一执行接口、注册协议和 RPC；算法 ABI 由具体适配实现处理 |
| D08 | plugin_id 是稳定、可读的插件标识；直接作为逻辑路由查找键 |
| D09 | version 与 instance_id 分别表示实现版本和本次进程实例；source 只表示来源 |
| D10 | SDK 首期提供阻塞 Calculate；内部使用有界异步 Job，返回实际坐标轴 |
| D11 | 声场输入输出使用独立二进制业务协议，整条链路原样支持二进制载荷 |
| D12 | 首期明确选择实现，不按“都能算 TL”自动替换插件 |
| D13 | 一次 Calculate 的所有断面固定相同实现版本、包摘要和业务协议 |
| D14 | 首期不自动重试计算、不透明重发执行请求；失败停止新增派发并收敛在途请求 |
| D15 | 请求超时与算法实际停止分别记账；外部 Model 不承诺强制取消 |
| D16 | 功能和数值验收以 ScjsExeNew 的实际目标调用链为依据 |
| D17 | 环境读取首期覆盖 data/ 中现有数据布局；底质来源单列待确认 |
| D18 | 成功结果在声明期限内可获取；容量不足时拒绝新接纳，不能提前淘汰承诺保留的结果 |

对旧 DCP 内部接口不建立兼容层。外部 Model 包格式和实际导出 ABI 仍须支持。

### 1.3 功能范围

1. 单次 SDK 调用处理一个频率、多个方位。
2. 支持普通 FAST 路径以及 ACT/MIX 对两个声源深度分别计算后汇总的路径。
3. 覆盖目标路径的声速、地形、底质参数、适用分支的观测声速修正。
4. 覆盖生成 TL 所需的场类型、射线/波束参数、边界条件和垂直阵配置。
5. 一个分布式任务对应一个完整方位断面、一个频率、一个声源角色。
6. 原始环境文件在 SDK 所在机器读取；插件只接收已准备的数值断面。
7. 在同一实现的多个插件实例间分发任务；其他实现通过显式业务协议适配接入。
8. 返回错误、部分完成情况、仍可能运行的 Job，以及数据与算法来源记录。

### 1.4 非目标

- 导入 Global 全部服务、TaskClient、任务状态服务、数据库和固定部署目录。
- 引入独立环境管理服务、环境数据分发平台或对象存储集群。
- 用已有外部声场模型包替代本次提取的 FastAcoustic 核心。
- 包装并启动 ScjsExeNew 子进程。
- 首期发布本地计算 SDK、公开异步 SDK 句柄、自动重试或跨实现自动回退。
- 保持旧 CLI、TXT/BIN 文件命名和文件格式完全一致。
- 首期提供射线、到达结构、混响等其他算法产品。
- 首期承诺 Master 重启后的 Job 恢复和结果继续可查。
- 为假想扩展创建通用算法仓库、服务别名解析层或多级 Factory。

## 2 当前代码事实和数值基线

### 2.1 已核对的源码

| 来源 | 作用 |
|---|---|
| [ScjsExeNew.cpp](/home/ss/workspace/Global/3_basicService/1_acoustic/ScjsExeNew/ScjsExeNew.cpp) | FAST、ACT/MIX 分支与汇总 |
| [CalTLFast.cpp](/home/ss/workspace/Global/2_dependencies/models/fastAfModel/CalTLFast.cpp) | 环境准备、求解、TL 后处理与显示阈值 |
| [CalTLFast.h](/home/ss/workspace/Global/2_dependencies/models/fastAfModel/CalTLFast.h) | 入口声明和默认参数 |
| [CalEntity.h](/home/ss/workspace/Global/0_include/CalEntity.h) | 原参数、观测数据、垂直阵常数 |
| [QuerySpace.cpp](/home/ss/workspace/Global/1_libs/ncCommon/QuerySpace.cpp) | 断面查询和观测修正 |
| [NcDataReader.cpp](/home/ss/workspace/Global/1_libs/ncCommon/NcDataReader.cpp) | NetCDF 读取 |
| [NcMetadataCache.cpp](/home/ss/workspace/Global/1_libs/ncCommon/NcMetadataCache.cpp) | 元数据缓存 |
| [architecture.md](/home/ss/workspace/dcp/docs/architecture.md) | 当前执行、路由与生命周期合同 |
| [reference.md](/home/ss/workspace/dcp/docs/reference.md) | 当前 HTTP、插件、配置与部署参考 |
| [verification.md](/home/ss/workspace/dcp/docs/verification.md) | 实际构建、测试和检查入口 |

DCP 当前受版本管理的源码已恢复为上述 HEAD，静态身份库为 Schema v5，仍使用 Model/Host 两类宿主。
本计划中的统一接口、plugin_id、二进制 Job 和声场模块均未实施，不能作为当前完成能力引用。

Global 核对基线为 HEAD e95e954bd95e38f0f3cb14e6c3ee9f23ce03ab3a；
数值对照使用当前实际文件内容，因此同时登记关键源文件的 SHA-256，避免仅以提交号替代源码身份。

| Global 源文件 | 当前内容 SHA-256 |
|---|---|
| ScjsExeNew.cpp | ad10ec26b589126612f0b69590b366ef78cbed89361592d5329924a21bc805f2 |
| CalTLFast.cpp | 44bd89146a3d2abdb8bd054d6cdf83289e559af91b1272405bb46072a68ff916 |
| CalEntity.h | 624217c013824c2155f52b15701be0247a34d4e3da55e913318b1dea2a5bb343 |
| QuerySpace.cpp | 690a813557e809b939258e9f6922f0889b452224bead14358cae8c56088dfc0e |
| JsonPro.cpp（观测输入解析） | c13812beb5ad89e3fc850484f00da1f7210ccdb8727fd59aa943a3be0dc4a5e6 |

### 2.2 原实现中必须进入验收合同的行为

| 位置/行为 | 本计划的处理 |
|---|---|
| ACT/MIX 分别使用 tar_deep、sonar_deep 调用目标函数 | 两个声源角色的独立断面任务 |
| 普通 FAST 分支使用 tar_deep | 源深度映射以实际代码为准 |
| ACT/MIX 对两份 TL 做 (TL1 + TL2) / 2 | 首期保留 dB 域算术平均规则 |
| ACT/MIX 对两份 MinVal 也做算术平均 | 保留显示阈值的合成规则 |
| 普通 FAST 不传入观测参数；ACT/MIX 传入观测参数 | 保留原分支生效范围，记录观测是否实际应用 |
| 观测结构的 L 注释为 m，但调用中又乘 1000 | P0 用实际样本核对单位，不把注释当作已验证合同 |
| 声速来源由路径长度判断，月份由文件名解析 | 新实现使用显式 DatasetSpec，并对照数值输入 |
| 旧声速缓冲固定 100 层 | 按实际维度分配；WOA 文件有 102 层 |
| 声速和地形各有自身采样间距 | 分开保留声速轴、地形轴与输出网格 |
| 声速远端外推点和固定边界处理 | 在 AcousticEnvironmentPreparer 中逐项迁移和测试 |
| 求解先取声压模平方、平滑，再开方和转 dB | 全链纳入 TlSolver |
| TL 中间结果有 float 取整再写入 double | 保留计算顺序；首期传输和公开结果使用 double |
| JSON 解析将射线角度先转成 float | 内存入口保留有效角度精度，不能直接以 double 替代原解析路径 |
| 高斯镜像边界只执行一次映射，轴不足 3 点可能越界 | 明确小网格处理并补回归；原越界结果不作为数值基线 |
| MinVal 被统计显示阈值覆盖 | 命名为 displayMinTlDb；真实最小值单独命名 |
| 接收网格由起止点和点数构建 | 返回引擎实际坐标，不按请求步长重建 |
| 旧输出按最小深度层数裁剪、用固定间隔命名 | SDK 返回逐断面网格，单列旧导出差异 |
| 底质有 0.80 初始化和 0.5 NaN 替代等不同处理 | 分别记录，不能合并为一个“原默认值” |

### 2.3 两层数值对照

**第一层：求解核心对照。**

对相同的已采样环境断面和求解参数，分别执行原 FastAcoustic 与新 TlSolver。
比较实际坐标轴、TL、显示阈值、垂直阵输出选择和失败行为。

**第二层：完整流程对照。**

对相同原始文件、地理位置、方位和声学参数，对照环境采样、单断面结果和最终汇总。
第一层通过不能替代第二层通过。

要求：

- 调整实现前冻结输入、原输出、源码版本、编译器、线程配置与误差口径。
- 原程序的越界、未初始化数据等未定义行为不构成数值兼容要求。
- 有效输入保持目标数值行为；非法输入改为明确错误并记录差异。
- 底质文件或观测样本缺失时，标记对应完整流程未验证；合成夹具不能替代真实原流程结论。

### 2.4 已重放的原求解基线（P0 取证）

2026-10-02 在独立临时目录编译并运行当前 Global 引擎与 CalTLFast.cpp 中的
FastAcoustic、索引、高斯滤波、中值及样本标准差函数。原函数逐字提取；
另一个测量入口只在 run() 返回后复制实际坐标，每次都验证其 TL 与未插桩原函数完全一致。

- 编译器：g++ 15.2.0；C++17、-O2、-DNDEBUG；NumThreads=1。
- 原仓库内 Eigen 为 3.3.8，nlohmann/json 为 3.11.3；这是对照构建的实际版本，
  不是 DCP 新依赖版本已经冻结的证明。
- 合成环境：1000 m 平底、1500 m/s 等声速、底质声速 1650 m/s、密度 1.8；
  频率 1000 Hz、源深度 500 m、距离 0—5000 m，实际接收网格 11 × 51。
- 每个结果有 561 个 double TL 点，即 4488 字节原始数组；这是小型基线，不能替代生产容量测量。
- 7 组输入各重复 3 次，单线程 TL 字节一致，所有值有限。
  两种垂直阵采用 2.54 m 间距、Uniform、NormalizePower=true、PhaseSign=-1。

| 样例 | TL 模式 | 射线数 | 垂直阵阵元数 | minTlDb | displayMinTlDb |
|---|---|---:|---:|---:|---:|
| incoherent | Incoherent | 91 | 0 | 44.844928741 | 10.0 |
| coherent | Coherent | 91 | 0 | 44.747528076 | 10.0 |
| semi_coherent | SemiCoherent | 91 | 0 | 48.793678284 | 10.0 |
| vertical_short | Coherent | 91 | 5 | 40.435489655 | 10.0 |
| vertical_long | Coherent | 91 | 18 | 45.511085510 | 10.0 |
| legacy_beam_b_angles | Incoherent | 91 | 0 | 44.790973663 | 10.0 |
| rays_1001 | Incoherent | 1001 | 0 | 44.845756531 | 20.0 |

当前原 bhc_interface 编译单元的强符号链接闭包为 16 个引擎 .cpp：

- algorithm：AttenMod、arr、bisection_arrivals、boundry、influence、pchipMod、run、splinec、sspMod、step、trace、tx_vertical_array。
- module：bhc_interface、json_in_out。
- util：util；convergence：ray_region_analyzer。

去除 fast_ray_preview.cpp 与 fast_ray_preview_interface.cpp 后，链接、运行成功，
incoherent 结果与完整 18 文件构建逐字节一致。上述闭包包含当前大接口直接引用的辅助实现；
它不是未来内存 TL 入口的最小可达函数清单。P4 仍需在替换入口后确认具体闭包，保留必要传播算法，
避免引入射线诊断服务和文件导出流程。

取证目录为 /tmp/dcp-original-tl-p0-d6tdsf51，包含 CMakeLists.txt、原函数提取、测量入口、输入、
逐次实际坐标/TL、源码 manifest、link-closure.json 和 report.json。
report.json 的 SHA-256 为 4d1da9ae15ef4f1c27fb4bc7f39d37431674b78df28eef899e80542a2d04e929。

~~~bash
cmake -S /tmp/dcp-original-tl-p0-d6tdsf51 -B /tmp/dcp-original-tl-p0-d6tdsf51/build \
  -G Ninja -DCMAKE_BUILD_TYPE=Release '-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG'
cmake --build /tmp/dcp-original-tl-p0-d6tdsf51/build --parallel 2
/tmp/dcp-original-tl-p0-d6tdsf51/build/original_tl_baseline \
  /tmp/dcp-original-tl-p0-d6tdsf51/cases/incoherent/input.json \
  /tmp/dcp-original-tl-p0-d6tdsf51/replay-incoherent
~~~

临时目录中的 native-f64 文件仅用于本机逐字节核对，不是声场业务协议。
JSON 结果保存可重放坐标与数值；7 组输入、结果及源文件摘要已归档到 test/acoustic/fixtures。
P4 继续补齐正式对照构建入口，不能依赖临时目录作为最终交付材料。

本次证明原核心及 TL 后处理能够独立重放；没有运行新 TlSolver，也没有证明
ScjsExeNew 的完整环境采样、ACT/MIX 汇总和原底质文件流程等价，P0/P8 的这些门禁继续保留。

## 3 模块划分与执行流程

### 3.1 模块责任

| 分组 | 责任 | 主要消费者 |
|---|---|---|
| platform | 分布式执行、注册、路由、Job、传输、生命周期 | Master、Worker、Standalone、插件程序 |
| modules/environment | 环境读取、坐标、缺测值、通用采样和观测处理 | 声学准备、环境测试、后续业务 |
| modules/acoustic | 声学准备、类型、单断面求解和业务编解码 | SDK、内置声场插件 |
| plugins/Builtin/acoustic_tl | 把声场求解接入统一执行接口 | Worker |
| plugins/External/Model | 把既定外部 Model 包接入统一执行接口 | Worker |
| sdk/acoustic | 公开 Calculate、规划、DCP 调用、汇总与回调 | 外部 C++ 应用 |

modules 是可复用业务实现，SDK 是公开接口和远程编排实现。模块不自动成为插件，
也不自动对外安装全部内部头文件。

### 3.2 执行流程

~~~mermaid
flowchart LR
    Caller["调用方应用"] --> SDK["声场 SDK：Calculate"]
    SDK --> Env["environment：读取和采样"]
    Env --> Prep["acoustic：声学准备"]
    Prep --> SDK
    SDK -->|"HTTP：有界提交 Job"| Master["Master"]
    Master -->|"brpc"| Worker["Worker"]
    Worker -->|"统一执行 RPC"| Native["dcp_acoustic_tl"]
    Worker -->|"统一执行 RPC"| Model["dcp_model"]
    Native --> Solver["本地 TlSolver"]
    Model --> External["外部 Model 动态库"]
    Master --> Store["JobResultStore"]
    SDK -->|"查询与取回结果"| Master
    SDK --> Caller
~~~

两类插件使用相同平台合同，业务载荷可以不同。声场 SDK 默认只选择支持
acoustic.tl.section 合同的目标插件。

### 3.3 进程与启动职责

- SDK 是库，在调用方进程内执行。
- dcp_acoustic_tl 和 dcp_model 是独立进程，可各自启动多个实例。
- PluginHostApp 是每个插件程序内部的生命周期装配对象。
- 命令行、脚本、systemd 或容器监督器负责启动插件。
- Worker 接受插件主动注册并转发任务。
- Standalone 组合正式 MasterApp 和 WorkerApp；插件仍在独立进程中计算。

进程名可区分实现，日志同时包含 plugin_id、版本、instance_name 和 instance_id。

## 4 目标源码目录及文件责任

### 4.1 目录总览

下面是目标树。*.h/.cpp 表示成对文件；Main 文件不为满足形式增加空头文件。
既有 Master、Worker 内部划分在迁移时保留，不借目录调整重写其调度逻辑。

~~~text
dcp/
├── CMakeLists.txt
├── VERSION
├── conanfile.py
├── include/
│   └── dcp/acoustic/
│       ├── Export.h
│       ├── AcousticClient.h
│       ├── ClientOptions.h
│       ├── TlRequest.h
│       ├── TlResult.h
│       ├── SolverParameters.h
│       ├── EnvironmentOptions.h
│       ├── Progress.h
│       └── CalculationError.h
├── src/
│   ├── CMakeLists.txt
│   ├── platform/
│   │   ├── CMakeLists.txt
│   │   ├── common/
│   │   │   ├── CMakeLists.txt
│   │   │   ├── Config/
│   │   │   ├── Log/
│   │   │   ├── Net/
│   │   │   ├── Identity/
│   │   │   ├── Plugin/
│   │   │   │   ├── PluginIdentity.*
│   │   │   │   └── PluginDescriptor.*
│   │   │   ├── Execution/
│   │   │   │   ├── ExecutionContract.*
│   │   │   │   └── ExecutionPayload.h
│   │   │   └── Protocol/
│   │   │       ├── ProtocolValidation.*
│   │   │       ├── Common/
│   │   │       │   ├── common_v3.proto
│   │   │       │   └── execution_v3.proto
│   │   │       ├── MasterWorker/
│   │   │       │   ├── master_control_v3.proto
│   │   │       │   └── worker_execution_v3.proto
│   │   │       ├── WorkerPlugin/
│   │   │       │   ├── plugin_registration_v3.proto
│   │   │       │   └── plugin_runtime_v3.proto
│   │   │       └── Acoustic/
│   │   │           └── acoustic_section_v1.proto
│   │   ├── master/
│   │   │   ├── App/
│   │   │   ├── Http/
│   │   │   ├── Job/
│   │   │   │   ├── JobService.*
│   │   │   │   ├── JobExecutor.*
│   │   │   │   ├── JobRegistry.*
│   │   │   │   └── JobResultStore.*
│   │   │   ├── Worker/
│   │   │   └── Runtime/
│   │   ├── worker/
│   │   │   ├── App/
│   │   │   ├── Task/
│   │   │   ├── Plugin/
│   │   │   └── Master/
│   │   ├── standalone/
│   │   └── plugin/
│   │       ├── CMakeLists.txt
│   │       ├── README.md
│   │       ├── PluginExecutor.h
│   │       ├── PluginExecutionContext.h
│   │       ├── PluginExecutionLimits.h
│   │       ├── Identity/
│   │       │   └── PluginIdentityResolver.*
│   │       ├── Runtime/
│   │       │   ├── PluginRuntime.*
│   │       │   ├── RegistrationSession.*
│   │       │   └── PluginShutdown.*
│   │       ├── Rpc/
│   │       │   ├── PluginRuntimeRpc.*
│   │       │   └── PluginRegistrationClient.*
│   │       └── App/
│   │           ├── PluginHostApp.*
│   │           └── PluginProcessOptions.*
│   ├── modules/
│   │   ├── CMakeLists.txt
│   │   ├── environment/
│   │   │   ├── CMakeLists.txt
│   │   │   ├── README.md
│   │   │   ├── EnvironmentTypes.h
│   │   │   ├── DatasetSpec.h
│   │   │   ├── EnvironmentReader.*
│   │   │   ├── SectionSampling.*
│   │   │   ├── SoundSpeedAssimilation.*
│   │   │   └── Netcdf/
│   │   │       ├── NcDataReader.*
│   │   │       ├── NcDatasetLayout.*
│   │   │       └── NcMetadataCache.*
│   │   └── acoustic/
│   │       ├── CMakeLists.txt
│   │       ├── README.md
│   │       ├── SectionTask.h
│   │       ├── SectionResult.h
│   │       ├── EnvironmentSection.h
│   │       ├── Preparation/
│   │       │   └── AcousticEnvironmentPreparer.*
│   │       ├── Solver/
│   │       │   ├── TlSolver.*
│   │       │   ├── FastAcousticInput.*
│   │       │   ├── TransmissionLoss.*
│   │       │   └── Engine/
│   │       │       ├── README.md
│   │       │       ├── AcousticEngine.*
│   │       │       ├── EngineParameters.h
│   │       │       ├── Run.*
│   │       │       ├── Trace.*
│   │       │       ├── Step.*
│   │       │       ├── Influence.*
│   │       │       ├── Boundary.*
│   │       │       ├── SoundSpeed.*
│   │       │       ├── Attenuation.*
│   │       │       ├── Interpolation.*
│   │       │       └── VerticalArray.*
│   │       └── Codec/
│   │           └── SectionCodec.*
│   ├── plugins/
│   │   ├── CMakeLists.txt
│   │   ├── README.md
│   │   ├── Builtin/
│   │   │   └── acoustic_tl/
│   │   │       ├── CMakeLists.txt
│   │   │       ├── README.md
│   │   │       ├── AcousticTlMain.cpp
│   │   │       └── AcousticTlExecutor.*
│   │   └── External/
│   │       └── Model/
│   │           ├── CMakeLists.txt
│   │           ├── README.md
│   │           ├── ModelMain.cpp
│   │           ├── ModelExecutor.*
│   │           ├── ModelPackage.*
│   │           └── ModelLibrary.*
│   └── sdk/
│       ├── CMakeLists.txt
│       └── acoustic/
│           ├── CMakeLists.txt
│           ├── README.md
│           ├── AcousticClient.cpp
│           ├── TaskPlanner.*
│           ├── DcpJobClient.*
│           └── ResultAssembler.*
├── examples/acoustic/
│   ├── CMakeLists.txt
│   ├── CalculateTl.cpp
│   └── README.md
├── test/
│   ├── common/...
│   ├── master/...
│   ├── worker/...
│   ├── plugins/{unit,integration,system}/
│   ├── standalone/...
│   ├── environment/{unit,integration}/
│   ├── acoustic/{unit,integration,system}/
│   ├── fixtures/
│   │   ├── acoustic/
│   │   └── model/
│   └── scripts/test_*.py
├── config/plugins/
│   ├── acoustic_tl.example.yaml
│   └── model.example.yaml
├── resources/db/
├── cmake/
│   ├── DcpDependencies.cmake
│   └── DcpAcousticConfig.cmake.in
├── scripts/
├── data/                         # 本机数据，不随源码包/SDK 自动分发
└── docs/
    ├── acoustic-integration-plan.md
    ├── architecture.md
    ├── reference.md
    └── verification.md
~~~

### 4.2 文件拆分原则

- PluginExecutor.h 只定义统一执行入口；不为它单独建立 Core 目录。
- PluginDescriptor 是跨进程目录描述所需的值对象，因此归 platform/common。
- Runtime 持有队列、锁、线程、在途状态；Rpc 负责 protobuf 与内部类型转换；App 装配和回滚。
- Master/Worker 已有纯 core 的约束继续保留；目录调整不允许传输和线程依赖倒灌。
- EnvironmentReader 隐藏 NetCDF 句柄、变量布局、局部读取和缓存。
- AcousticEnvironmentPreparer 负责求解器特有外推、海底边界与参数整理。
- TlSolver 包含数值求解和必要后处理；其线程实现不放进平台纯 core。
- SectionCodec 是业务协议适配实现，protobuf 类型止于其实现文件。
- DcpJobClient 属于 SDK 的内部远程接口；用真实 HTTP 适配和测试适配验证编排。
- Engine 文件名是目标拆分；P0 根据真实编译依赖补全清单，不按目录名整包复制无关算法。
- 公开头文件只保留一份。SolverParameters 等共享声学值类型可由模块类型 target 使用；
  模块依赖公开类型不等于依赖 SDK 动态库。
- 不在每个内部模块再建立重复的 module/include/module 路径；target 显式暴露所需 include 根。

### 4.3 现有目录迁移

| 现位置 | 目标位置/处理 |
|---|---|
| src/common | src/platform/common，保留窄依赖目标 |
| src/master、src/worker、src/standalone | 对应迁入 src/platform |
| src/plugins 中通用运行实现 | src/platform/plugin |
| src/plugins/Model 和相关 Loader | 按责任整理到 src/plugins/External/Model |
| src/plugins/Host、IPlugin 与通用动态工厂 | 完成新链路和测试替换后移除 |
| 根 plugins/demo_model 等测试示例 | 核对实际用途后迁为测试夹具或正式 Builtin 插件 |
| 根 plugins/ | 完成引用盘点后结束“第二个插件源码根”的用法 |

迁移包括 CMake、include 路径、脚本、测试标签、依赖检查器和文档。
对未提交文件逐个确认用途，不能通过整目录覆盖或 Git reset 完成迁移。

Proto 随 common 迁到 src/platform/common/Protocol，仍只在这个入口统一生成。
实施时同步更新 AGENTS.md 中的源码地图与 Proto 路径。

## 5 插件身份、目录与版本选择

### 5.1 标识字段

| 字段 | 语义与约束 |
|---|---|
| plugin_id | 一类具体实现的稳定标识，如 dcp.acoustic_tl；同一 DCP 静态登记目录中唯一 |
| display_name | 可读展示名称，可修改，不参与选择 |
| version | 该实现的发布版本；内置产物首期从 VERSION 取得 |
| package_digest | 包内容摘要，用于防止相同版本号对应不同内容 |
| instance_id | 每次进程启动生成的 UUID，不复用 |
| instance_name | 运维配置名，如 acoustic_tl_node01 |
| source | builtin / external，只用于说明来源 |
| adapter | 外部 Model 标记为 model；内置实现可为空 |
| operation | 插件支持的业务操作名 |
| input/output schema | 每个操作接受和输出的协议及版本 |

plugin_id 使用小写字母、数字和点/下划线/连字符，长度限定为 1～128 字节，
首字符为字母；禁止斜线、空白、路径片段和 URL 转义歧义。解析入口统一验证。
标识和版本作为值使用，不直接拼成任意文件访问路径。

### 5.2 身份、路由与实例的关系

对外只暴露一个目标标识 plugin_id。内部查询使用：

~~~text
plugin_id + exact_version + package_digest + operation + schema
    → 支持该合同的 Worker
    → Worker PluginDirectory 中可接纳的实例
    → endpoint + instance_id
~~~

route_key 不再是独立配置身份；删除重复的 type/subtype/id 到 route_key 转换。
若内部过渡代码仍保留 routeKey 名称，其值只能是 plugin_id，并在收尾阶段统一命名。

职责继续分离：

- 静态目录记录可安装和允许使用的实现。
- PluginDirectory 是 Worker 实时实例、租约和路由的权威。
- Master 使用 Worker 上报的目录选择 Worker。
- plugin_runtime.db 只作运维投影，不能决定调度。
- instance_id 防止旧请求影响同端点的新实例，不承担身份认证职责。

### 5.3 静态身份库

保留 plugin.db 作为安装登记目录，不让每个运行实例自行写入静态身份。

目标数据关系：

~~~text
plugin
  plugin_id           PRIMARY KEY
  display_name
  source
  adapter
  enabled

plugin_release
  plugin_id           REFERENCES plugin
  version
  package_digest
  external_name       可空
  external_version    可空
  enabled
  PRIMARY KEY(plugin_id, version)
~~~

规则：

1. 相同 plugin_id/version 的包摘要不同，安装或启动校验失败。
2. 内置插件由编译描述给出标识、版本、操作；运行配置不能伪装为其他实现。
3. 外部 Model 配置显式给出 plugin_id 和包路径；ModelPackage 读取既定元数据。
4. PluginIdentityResolver 校验登记映射、模型名称、版本和包摘要，形成有效描述。
5. 外部多个模型使用各自的 plugin_id，共用 dcp_model 程序。
6. 不要求修改外部 model_info.json 来加入 DCP 字段。
7. Schema 编号在 P0 盘点已发布版本与未提交 v6 改动后分配；不能占用已发布编号。
8. 不维持旧逻辑身份兼容接口；已有模型登记信息必须显式转录并核对，不能整库覆盖丢失。

### 5.4 一次 SDK 调用如何固定实现

- ClientOptions 明确指定 pluginId；可指定精确版本。
- 开始 Calculate 时读取插件目录，检查声场操作、schema、容量和可用版本。
- 未指定版本时，只接受目录中的一个可用版本；多个可用版本时要求明确指定，
  不按字符串排序选择“最新”。
- 固定版本和摘要后，同一次 Calculate 的所有断面携带相同执行目标。
- 后续目标不可用则失败，不改投另一个版本。
- 每个 Job 的结果元数据回显所选实现，汇总时再次验证。
- 同名 TL 能力不代表数据合同和数值等价。外部实现接入声场 SDK 前必须提供显式业务适配。

## 6 统一插件执行接口与生命周期

### 6.1 内部 C++ 接口

~~~cpp
namespace dcp::plugin {

class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;

    /**
     * @brief 同步执行一次已通过平台协议校验的业务请求。
     * @note 参数仅在调用期间借用；返回值拥有结果。
     *       不保存 request/context 引用；异常由运行框架边界转为失败。
     */
    virtual execution_contract::ExecutionOutcome Execute(
        const ExecutionRequest& request,
        const PluginExecutionContext& context) = 0;
};

}  // namespace dcp::plugin
~~~

- ExecutionRequest：requestId、operation、带 schema 的输入载荷。
- PluginExecutionContext：本地单调时钟期限、协作停止查询、允许使用的线程等执行资源。
- ExecutionOutcome：沿用并改造现有统一结果约定，成功载荷与错误互斥。
- 错误可以另带有限大小的算法诊断；诊断不作为成功结果解释。
- 这个接口由同一 DCP 工具链编译，不作为跨编译器动态库 ABI 发布。
- 注册描述和加载行为不混入 Execute；完成初始化之后再构造运行框架。
- 删除重复 PluginExecuteResult，统一调用者、RPC 适配和测试。

### 6.2 两个具体实现

**AcousticTlExecutor：**

1. 检查操作和声场协议版本。
2. 解码 SectionTask 并建立业务不变量。
3. 调用 TlSolver。
4. 编码 SectionResult。
5. 返回统一 ExecutionOutcome。

**ModelExecutor：**

1. 检查 model.invoke 及登记的输入合同。
2. 接收外部模型 JSON 原文。
3. 由 ModelLibrary 调用既有导出函数。
4. 按返回码、输出与异常生成统一结果。
5. 保留原算法返回码和有限诊断信息。

ModelLibrary 支持原 string_ref 与 cstr：

~~~cpp
int(const std::string& input, std::string& output);
int(const char* input, char** output);
~~~

string_ref 是 C++ ABI，要求匹配工具链。cstr 的输出释放遵循原模型约定，
当前适配按 malloc/strdup 兼容分配、free 释放；异常路径同样使用 RAII。
动态库必须活到所有实际执行结束，不能在请求超时后提前 dlclose。
默认单实例 maxRunning=1；提高外部模型并发前必须有线程安全依据。

### 6.3 Runtime 和 App 的职责

~~~text
具体 Main
  → 读取本实例配置
  → 解析静态身份
  → 初始化本地求解器 / 加载外部 Model
  → 构造 Descriptor、Executor、Runtime
  → PluginHostApp 启动 RPC 与注册会话
~~~

PluginHostApp 不拉起其他插件进程，不识别外部算法函数签名。
Runtime 的同步 Execute 在线程/执行资源中运行，RPC 使用异步完成回调。

完成、超时与停止规则：

- 回调允许立即执行，也允许异步执行，只能完成一次，在内部锁外调用。
- Runtime 独占 Executor；请求状态持有输入、Controller、response、Channel 和 permit 的必要生命周期。
- 超时可以先对外完成，但真实执行槽保留到算法实际退出。
- 迟到的成功结果不能覆盖已确定的超时或失败结果。
- Start/Stop 串行、幂等；每个启动阶段支持逆序回滚。
- 停止时先关接纳门，Runtime 请求停止，停止注册会话并关闭/排空 RPC，再等待真实执行退出，
  最后释放 Executor 与动态库。具体锁与 join 顺序以生命周期测试验证。
- 禁止在完成回调内调用等待自身排空的 Stop。
- 外部算法无法协作取消时，进程监督器可以按运维策略终止进程；
  这种终止不包装成“单个算法安全取消成功”。

## 7 HTTP、RPC 与二进制业务协议

### 7.1 协议分层与版本

分成两个相互独立的合同：

1. 平台执行合同：选择实现、操作、期限、载荷类型、状态和错误。
2. 声场业务合同：环境断面、声学参数、TL 数组、坐标轴和业务关联字段。

平台不解释声场数组；只识别并校验载荷长度与描述信息。
Builtin/External 使用同一平台合同，各自可以携带 protobuf 二进制或 Model JSON。

本轮身份、载荷和 Job 返回方式均为破坏性变更，计划统一使用：

| 协议 | 目标版本 |
|---|---|
| 北向 HTTP | /api/dcp/v2 |
| Master/Worker/Plugin 内部 RPC | v3 |
| 声场断面业务协议 | acoustic.section.v1 |

上一轮讨论中的 v1 HTTP 地址用于展示调用形状，本文件统一为新的 v2 路径。
实施时同步替换全部调用者、配置、脚本和测试，不并行维护旧执行链。
注册和 Probe 必须检查协议版本，旧进程不能被误认为支持新执行合同。

### 7.2 对外 HTTP

~~~http
GET  /api/dcp/v2/plugins
GET  /api/dcp/v2/plugins/{plugin_id}
POST /api/dcp/v2/plugins/{plugin_id}/jobs
GET  /api/dcp/v2/jobs/{job_id}
GET  /api/dcp/v2/jobs/{job_id}/result
~~~

首期 SDK 的阻塞 Calculate 在库内实现，不再为它增加一条长期阻塞的同步 HTTP 执行旁路。

**目录接口：**

返回插件标识、展示名、来源、可用版本与摘要、operation、输入输出 schema/encoding、
可接纳载荷上限和聚合可用性。实例端点不是调用方的路由配置。

**提交接口：**

HTTP body 直接承载业务数据。元数据放在固定请求头，避免 JSON 包装二进制：

| 请求头 | 含义 |
|---|---|
| Content-Type | application/x-protobuf 或 application/json |
| DCP-Plugin-Version | 精确实现版本 |
| DCP-Package-Digest | 本次调用固定的包摘要 |
| DCP-Operation | 如 acoustic.tl.section 或 model.invoke |
| DCP-Input-Schema | 输入 schema 标识 |
| DCP-Input-Schema-Version | 输入 schema 版本 |
| DCP-Request-Id | 本次提交的关联标识 |
| DCP-Timeout-Ms | 从接纳开始允许消耗的剩余执行时间 |
| DCP-Max-Result-Bytes | 调用方允许的结果大小，用于有界接纳 |

这些头由 SDK 自动设置。公开 SDK 用户不手动编码协议。
服务器验证必需头、重复/冲突字段、整数范围和 body 长度，再建立有效执行命令。
算法版本、schema 和容量信息由正式注册描述验证，不能仅相信客户端声明。

接纳成功返回 202，包含：

~~~json
{
  "job_id": "<服务端分配的唯一标识>",
  "request_id": "<回显提交关联标识>",
  "state": "queued",
  "plugin_id": "dcp.acoustic_tl",
  "version": "<已固定的版本>",
  "package_digest": "<已固定的摘要>",
  "result_retention_ms": "<接纳时承诺的数值>",
  "status_url": "/api/dcp/v2/jobs/<job_id>",
  "result_url": "/api/dcp/v2/jobs/<job_id>/result"
}
~~~

上例是字段示意；实际 duration/bytes 等字段必须为数值，不能返回带占位符的字符串。

**状态接口：**

- queued、running、succeeded、failed、timed_out 为平台 Job 状态。
- 成功时包含结果大小、schema、编码、完成时间与 result_expires_at。
- 失败时包含统一错误码、说明和 execution_may_continue。
- 状态查询不返回大型业务结果。
- request_id 仅作关联，不承诺幂等提交或 exactly-once。
- 若提交请求已发出但 202 丢失，SDK 记录“是否接纳未知”，不自动重新提交。

**结果接口：**

- succeeded 且未过期：200，原始二进制或 JSON，携带长度、schema 和固定实现信息。
- 尚未完成：409，结构化状态错误。
- 已失败/超时：409，返回 Job 错误信息，不伪装为正常 TL。
- 结果过期且保留了墓碑：410。
- 不存在或服务重启后无法识别：404。
- 存储故障：明确的服务错误，不返回截断的成功响应。

### 7.3 内部 RPC 结构

以下表示语义字段，最终 .proto 按项目 PascalCase/snake_case 规范定义：

~~~text
ExecutionTarget
  plugin_id
  exact_version
  package_digest
  operation

ExecutionPayload
  schema_id
  schema_version
  encoding
  bytes data

ExecuteRequest
  request_id
  expected_instance_id
  target
  remaining_timeout_ms
  max_result_bytes
  input

ExecuteResponse
  request_id
  oneof outcome
    result
    error

ExecutionError
  code
  message
  execution_may_continue
  optional external_code
  optional bounded_diagnostics
~~~

- Master→Worker 的 expected_instance_id 固定 Worker 实例。
- Worker→Plugin 的 expected_instance_id 固定插件实例。
- 每跳在真实派发时扣除本地排队/处理时间，发送剩余时间。
- 不跨机器传递 steady_clock 时间点。
- 请求中不同时携带 bool success 和互相矛盾的错误码。
- 公共 C++ 合同不依赖 protobuf；RPC 适配做一次解码/转换。
- 注册、心跳、Probe 和 Worker 目录报告一起升级，不能只修改 Execute。
- Worker 与 Master 不链接 acoustic_section_v1 生成库，也不反序列化声场业务数据。

### 7.4 声场编解码

声场 protobuf 采用明确消息与 packed double 数组：

- 数组维度、顺序、单位固定在 schema 中。
- TL 和坐标轴首期使用 double；不在迁移中引入 float32 压缩误差。
- 每个消息包含任务关联信息、实际维度与 schema 版本。
- SectionCodec 接口输入输出为 C++ 值类型和拥有字节的容器。
- 不以 JSON 数字数组、Base64 或 C++ 对象内存镜像传输 TL。
- 不序列化指针、size_t、std::vector 对象布局或 native struct。
- 校验维度乘法溢出、数组长度、枚举、有限数值和关联字段。
- 未知必需语义版本直接拒绝；兼容字段演进不得改变已有单位或数组方向。
- 首期不启用压缩；后续增加压缩必须另设解压后大小预算。

bytes 字段、HTTP body、存储和下载均使用带长度的数据接口。
回归测试必须包含 NUL 和非 UTF-8 字节，覆盖整个 SDK→Master→Worker→Plugin→SDK 链路。

## 8 Job、结果存储与容量预算

### 8.1 Job 与实际执行状态分开

Master 拥有 Job；SDK 持有本次 Calculate 的有界协调状态；插件 Runtime 拥有真实执行状态。

~~~text
Job:
  接纳 → queued → running → succeeded / failed / timed_out

真实算法:
  未开始 → 正在运行 → 实际退出
~~~

Job 到达 timed_out 时，算法可能仍在运行。插件真实槽位、执行所借用数据和动态库继续保留。
Master/Worker 的传输请求可以结束，但不能将其等同于插件真实容量已经释放。

不建立另一个插件级持久 Job 系统。

### 8.2 结果存储

Master 增加 JobResultStore，首期使用本地受管目录保存成功结果：

1. 接纳时预留结果容量和终态记录容量。
2. 执行返回后，校验返回元数据及长度。
3. 在受管目录内写入临时文件，完成长度/完整性检查后原子发布。
4. 结果可读后，Job 才转为 succeeded。
5. 发布失败转为存储错误，不能报告 succeeded 后又找不到结果。
6. 状态仅保存结果引用与元数据，不把大数组长期留在 JobRegistry 内存中。
7. 结果下载持有读取租约；清理不能中途截断已开始的有效下载。
8. 清理只操作服务生成的受管文件，不能把业务输入中的路径当作删除目标。

存储在磁盘不代表首期具备重启恢复。Job 元数据仍可为内存状态；
Master 重启后，旧 Job 可能 404，孤立文件按明确的启动清理策略处理。
该限制写入 HTTP 和 SDK 文档。

### 8.3 成功结果可获取期限

resultRetention 从结果成功发布时开始计算：

~~~text
result_expires_at = completed_at + admitted_result_retention
~~~

- 202 返回接纳时冻结的保留时长。
- 完成状态返回绝对过期时间。
- 正常服务运行期间，未到期成功结果不能因容量压力提前淘汰。
- Job 元数据至少保留到结果过期；不能只保留文件却提前删除查询记录。
- 过期后允许清理；短期墓碑用于区分过期与未知。
- 客户端获取成功不自动缩短已承诺期限。
- 存储硬件故障、进程重启等故障边界另行说明，不宣称持久高可用。
- 保留时长必须在部署配置中显式给出；30 分钟只是此前解释用的例子，未确定为生产默认值。

### 8.4 接纳与背压

每层使用自身权威状态判断容量，成功预留后才能派发。

| 位置 | 需要约束的资源 |
|---|---|
| SDK | 总结果内存、已准备断面数、并发 HTTP 数、在途 Job 数、待解码字节 |
| HTTP | 接收 body 上限、并发上传、状态/下载并发 |
| Master | queued/running Job 数、输入字节、输出预留、结果存储容量 |
| Worker | 实际转发请求数和在途字节 |
| Plugin | queued/running 数、输入/输出大小、求解峰值内存、线程额度 |
| JobResultStore | 已存结果、未完成预留、正在写入/下载、磁盘安全水位 |

容量不足在执行之前返回明确 overload/resource_exhausted。
不得先接纳任意数量的任务，再通过删掉未过期成功结果回收容量。

排队输入与终态结果同时受“数量”和“字节”限制；只限制并发个数不足以限制内存。
存储预留是逻辑额度，还需检查专用目录可用空间和水位；实际写入失败仍走明确失败路径。

### 8.5 预算如何确定

对一个 double TL 断面：

~~~text
TL 数据字节 = 8 × depth_count × range_count
坐标轴字节 = 8 × (depth_count + range_count)
总结果字节 = TL + 坐标轴 + 元数据及协议开销
~~~

例如 1000×10000 个 TL 值本身约 76.3 MiB。这只是维度计算示例，不是实测任务规模。

P0/P8 必须测量：

- 典型、较大和声明最大支持请求的点数、射线数、垂直阵规模。
- 编码前后输入/输出字节，SDK、Master、Worker、插件峰值 RSS。
- protobuf、HTTP 和 RPC 缓冲带来的短期复制倍数。
- 求解与后处理额外内存，单任务耗时，结果写入和下载速度。
- 单次 Calculate 的最终返回内存；多任务有界派发不代表最终全量结果有界。
- 实际结果吞吐与保留时长对应的磁盘容量。

据此冻结部署 profile 中的请求、结果、并发、队列、总存储和保留时长。
SDK 在准备/派发前校验最终结果预算；超出支持范围应明确拒绝。
首期不通过“按距离随意切片再拼接”规避单断面上限，因为传播与平滑存在跨点依赖。

## 9 声场 SDK 的公开接口

### 9.1 入口形态

~~~cpp
#ifndef DCP_ACOUSTIC_ACOUSTIC_CLIENT_H
#define DCP_ACOUSTIC_ACOUSTIC_CLIENT_H

#include <functional>
#include <memory>
#include <variant>

#include "CalculationError.h"
#include "ClientOptions.h"
#include "Export.h"
#include "Progress.h"
#include "TlRequest.h"
#include "TlResult.h"

namespace dcp::acoustic {

using CalculateOutcome = std::variant<TlResult, CalculationError>;
using ProgressCallback = std::function<void(const Progress&)>;

class DCP_ACOUSTIC_API AcousticClient final
{
public:
    explicit AcousticClient(ClientOptions options);
    ~AcousticClient();

    AcousticClient(const AcousticClient&) = delete;
    AcousticClient& operator=(const AcousticClient&) = delete;

    /**
     * @brief 通过 DCP 完成一次声传播损失计算。
     * @param request 本次计算输入；返回前由调用方保持有效且不得并发修改。
     * @param progress 可空；在本次调用线程中串行调用，返回后不会再次调用。
     * @return 全部完成时返回 TlResult；否则返回包含在途任务说明的 CalculationError。
     * @note 同一个对象只允许一个活动 Calculate；不可在回调中销毁本对象。
     */
    CalculateOutcome Calculate(const TlRequest& request, ProgressCallback progress = {});

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_CLIENT_H
~~~

这是目标接口形态，实施时补全所有公开类型的中文 Doxygen。
对象构造复制配置，不进行网络请求；预期的配置、数据、网络和算法错误经 CalculateOutcome 返回。
标准库内存分配失败等异常不能冒充普通算法失败；文档明确该边界。

### 9.2 对外类型

| 类型 | 主要字段/行为 |
|---|---|
| ClientOptions | endpoint、pluginId、可选精确版本、总超时、轮询间隔、在途 Job 数、输入/结果内存上限 |
| EnvironmentOptions | 显式声速/地形数据集、覆盖策略、观测配置、底质参数来源 |
| TlRequest | 经度、纬度、月份/数据选择、频率、方位数组、计算模式、声源角色、接收网格与求解参数 |
| SolverParameters | 场类型、波束类型、射线角度/数量、步进、衰减、边界和垂直阵参数 |
| TlResult | 按原输入顺序排列的断面结果、数据来源、实现版本、有效参数与告警 |
| Progress | 阶段、总子任务数、完成子任务数、已汇总断面数 |
| CalculationError | 分类错误、说明、失败任务、已完成数量、已知 Job 标识、接纳未知/仍可能执行的请求 |

公共头中不出现 protobuf、brpc、NetCDF、Global 类型、TaskClient 或内部 PluginRuntime。
公开类型和导出符号不暴露内部 PImpl 的字段布局。

公共距离和深度统一为米，频率 Hz，角度度，声速 m/s。
密度和衰减必须分别声明单位，不能只暴露 alpha/rho 数值而不说明物理定义。

### 9.3 原参数映射

| 原输入 | 新接口语义 |
|---|---|
| jd/wd | longitudeDeg / latitudeDeg |
| freq | frequencyHz |
| Dirs | bearingsDeg，保留输入顺序和重复方位 |
| cal_range / RangeResolution | maxRangeM / rangeStepM，原 km 参数在迁移映射处转换 |
| DepthResolution | depthStepM |
| 普通 FAST 的 tar_deep | 单源 sourceDepthM |
| ACT/MIX 的 sonar_deep | 发射角色 transmitDepthM |
| ACT/MIX 的 tar_deep | 接收/目标角色 receiveDepthM |
| param2.pAPData | 显式 SolverParameters |
| array_mode / array_angle | VerticalArrayParameters |
| param3 观测数据 | 显式观测剖面与修正范围；对照原路径的有效范围为 ObsDataParam.l × 1000 m |
| 固定资源路径及文件名解析 | DatasetSpec / EnvironmentOptions |
| 状态服务与 FilePath | SDK 进度与内存结果，核心不保留远程状态服务依赖 |

ACT/MIX 使用相同地理起点、方位和频率，分别替换声源深度；不能按“回程”一词自行反转方位。

观测范围的源码证据：JsonPro.cpp 的 json2input_obsSound 将 JSON 的 l 原样赋给 L；
CalTLByFastModelByPtr_Param 将 L 乘 1000，距离也转换为米；QuerySpace.cpp 的修正核使用
exp(-(range / L)²)，两者必须同单位。公开接口使用米，对照工具按上述有效范围映射。
这证明当前执行路径的换算行为，不能证明历史调用方提供的 l 原本采用何种单位；
原始请求样本缺失时保留该项未核实，不在迁移中悄然删除乘 1000 或改变有效范围。

### 9.4 回调、线程和对象生命周期

1. 同一个 AcousticClient 首期最多一个活动 Calculate；并发/回调重入返回 Busy。
2. 不同对象可并发使用，但环境读取仍遵守底层 NetCDF 的线程约束。
3. SDK 内部可有 HTTP 和准备任务；进度统一汇聚到 Calculate 调用线程。
4. 回调在内部锁外执行，顺序串行，不要求用户处理多线程回调。
5. 回调只报告可观察阶段和完成计数，不伪造射线级进度。
6. 回调抛异常时，停止新增派发并按失败收敛，返回 CallbackFailed。
7. 用户回调执行耗时计入总调用时间；回调阻塞会延迟进度与收敛。
8. 返回前，SDK 发起的本地访问调用方数据的工作必须退出；不允许后台线程继续借用 request/callback。
9. 对象不得在 Calculate 仍活动时被销毁；回调不能销毁该对象。
10. 结果拥有自身数组，脱离客户端和内部网络缓冲后仍有效。

公开接口使用 STL，首期按受支持 Linux 工具链分发并声明 C++ ABI。
不承诺任意编译器、标准库和编译选项之间的二进制兼容。

### 9.5 有界任务编排

- 先校验请求、固定实现，估算最终结果规模。
- 任务规划器生成轻量任务计划；按窗口准备断面，避免一次读出全部环境和全部编码结果。
- 同一方位的声学环境供两个声源角色复用本地不可变数据；线上请求仍自包含。
- 只有窗口有空位时提交新 Job。
- 查询已接纳 Job 的状态，完成后及时下载、验证和汇总，释放中间载荷。
- 每次派发、轮询和下载检查总期限。
- 可多实例执行，汇总按 sectionIndex/sourceRole 归位，不按返回顺序拼接。
- 任一确定失败触发“停止新增派发”；在途请求在总期限内尽量收敛。
- 总期限到达时结束本地等待，返回已知未完成 Job 和可能继续执行的说明。

状态轮询是观察同一个 Job，不构成算法重试。提交失败、RPC 失配、超时和结果获取失败均不触发重新计算。
若算法仍在服务端运行，SDK 返回不代表服务端已经停止。

### 9.6 失败结果约定

- 只有全部必需断面成功且汇总校验通过，Calculate 才返回 TlResult。
- CalculationError 可描述哪些断面完成、哪些失败和哪些尚不确定。
- 首期不把部分 TL 当成完整成功；不返回没有掩码和说明的填零结果。
- 本地准备失败且尚未提交时，明确说明未启动远程执行。
- 202 丢失导致 Job 标识未知时，以 requestId/taskId 记录不确定提交。
- Master 重启后 Job 不可查询时，不自动重新提交。

## 10 断面任务、结果和汇总规则

### 10.1 任务粒度

~~~text
单源计算：N 个方位 → N 个 SectionTask
ACT/MIX：N 个方位 × 2 个声源角色 → 2N 个 SectionTask
~~~

每个任务包含完整的距离×深度接收网格，在插件内完成传播与 TL 后处理。
不将传播、平滑、dB 转换拆到不同插件；这些步骤属于一个数值合同。

多个插件实例执行同一实现的不同断面。未来增加新算法插件时，仍需声明各自的 operation 和业务合同，
不能仅根据 Builtin/External 或“声场”分类进行任意混排。

### 10.2 SectionTask

| 内容 | 字段与不变量 |
|---|---|
| 关联 | calculationId、taskId、sectionIndex、sourceRole |
| 方位 | bearingDeg；重复角度依靠 sectionIndex 区分 |
| 声源 | frequencyHz、sourceDepthM、垂直阵配置 |
| 输出网格 | 明确起止范围与请求点数/步长策略；实际轴由求解器返回 |
| 声速 | 独立 rangeM/depthM 轴及矩阵 |
| 地形 | 独立 rangeM 与 waterDepthM |
| 底质 | 常量或与底质采样轴对应的声速、密度、衰减及单位 |
| 求解参数 | 已校验的场类型、波束、边界、射线与步进 |
| 溯源 | 环境准备规则版本、数据标识、观测是否应用、必要有效参数 |
| 输出预算 | 允许的最大结果字节，由执行合同约束 |

EnvironmentSection 表示声学使用的数值环境组合；其内部复用 EnvironmentTypes 的剖面/地形值类型，
不复制另一套仅名字不同的通用数组对象。

### 10.3 SectionResult

| 字段 | 约定 |
|---|---|
| calculationId/taskId/sectionIndex/sourceRole | 必须与请求一致 |
| rangeM | 单调的实际接收距离轴 |
| depthM | 单调的实际接收深度轴 |
| tlDb | 深度主序；索引为 depthIndex × rangeCount + rangeIndex |
| minTlDb | TL 数组的真实最小值 |
| displayMinTlDb | 复现原 MinVal 的显示阈值 |
| effectiveParameters | 对结果有影响的最终求解参数 |
| provenance | 数据和算法来源、准备规则版本、观测处理记录 |

不同方位允许不同深度层数。SDK 返回逐断面数组，不强行构造规则三维张量或填补不存在的深度层。

单任务输出保持原 FastAcoustic 的有效点和 TL 后处理语义。
海底以下接收点是否保留等行为以原引擎基线确定；不在迁移中自行增加掩码改变数值集合。
若未来增加有效性掩码，应升级业务合同并给出旧行为差异。

### 10.4 ACT/MIX 汇总

对同一 sectionIndex：

1. 验证两个角色都成功，来源与固定实现一致。
2. 检查频率、方位、rangeM 和 depthM 对应关系。
3. 网格一致时逐点执行 dB 算术平均。
4. displayMinTlDb 按原两份显示阈值的算术平均计算。
5. minTlDb 从合成后的数组计算，不能把两个最小值的平均当成真实最小值。
6. 若网格不同，首期返回明确错误，不默默按索引拼接或插值。
7. 需要复现旧导出范围的数值对照，只比较旧程序实际输出的公共坐标范围，记录新增完整断面部分。

通常两个角色共用同一环境和接收网格。网格不一致属于需诊断的数值或输入问题，
不能用“取最小行数”掩盖实际坐标差异。

### 10.5 业务校验归属

- SDK 入口：公开参数、文件选择、模式组合和总规模。
- EnvironmentReader：文件结构、变量类型、坐标、缺测与覆盖。
- AcousticEnvironmentPreparer：海水有效性、声源与海底、求解器输入规则。
- SectionCodec/插件入口：不可信字节、维度、数值范围、版本与长度。
- TlSolver：已经建立的不变量和引擎执行错误，不反复解析公开配置。
- ResultAssembler：关联、实际坐标、角色完整性和实现一致性。

跨网络到达插件的数据必须重新验证；同一信任域内已经建立的不变量不在每层重复检查。

## 11 环境数据读取与准备

### 11.1 当前 data/ 的实测布局

以下为 NetCDF 文件头核对结果；没有加载整份数组，也没有据此宣称数值等价。

| 文件 | 主变量 | 原始维度顺序 | 坐标/单位注意事项 |
|---|---|---|---|
| GEBCO_2026.nc | elevation，short | lat=43200, lon=86400 | 地形高程，m；不能直接把陆地正高程取绝对值当水深 |
| sp_1.nc | sp_array，double | depth=78, lat=689, lon=1440 | lon 为 0～359.75；该字段未声明单位属性 |
| woa23_decav_t00_04.nc | t_an，float | time=1, depth=102, lat=720, lon=1440 | 年平均温度，degrees_celsius，存在缺测填充值 |
| woa23_decav_s00_04.nc | s_an，float | time=1, depth=102, lat=720, lon=1440 | 年平均实用盐度，单位 1，存在缺测填充值 |

已核对的坐标范围：

- GEBCO：经度约 -180～180、纬度约 -90～90，15 角秒网格。
- sp_1：纬度 -82～90、深度 0～6600；不能假设覆盖整个南极区域。
- WOA：经度 -179.875～179.875、纬度 -89.875～89.875、深度 0～5500。
- WOA 的 time=1 表示此文件中的单个年平均场，不等价于月数据集合。
- data/ 中没有底质文件。

首期 EnvironmentReader 支持上述四类布局。
TL 主链优先使用 sp_1 的直接声速数据；读取温盐不等于已实现温盐转声速。
温盐转声速需要另行冻结公式、压力/深度处理和对照数据，本计划不把它列为首期已确定的求解输入路径。

### 11.2 EnvironmentReader 接口责任

面向业务值类型提供读取和采样，接口形态为：

~~~cpp
EnvironmentField ReadSection(
    const DatasetSpec& dataset,
    const GeographicSection& section,
    const SamplingOptions& options);
~~~

这里表示职责，实际可失败结果采用仓库明确的结果类型。
EnvironmentField 区分地形、声速、温度、盐度，不用一个没有物理意义的任意三维数组承担全部语义。

DatasetSpec 至少声明：

- 数据布局类型、文件路径、主变量和坐标变量。
- 明确的时间选择；静态年平均文件只选择实际存在的记录。
- 单位解释与标准化规则。
- 覆盖范围之外的行为。
- 可选且显式的后备数据集；首期缺省行为为失败。
- 用于结果溯源的数据集标识与文件指纹。

对 sp_array 按原读取合同解释为声速；单位缺失作为数据布局约定登记，
P0 再结合原路径及有效数值样本确认，不能伪称文件元数据已经给出 m/s。

### 11.3 读取、缺测与线程规则

1. 使用局部 hyperslab/列/块读取，不把 GEBCO 全量载入内存。
2. 先读维度与坐标，按变量实际维度顺序定位数据，不写死所有文件都是 lat/lon/depth。
3. 显式处理经度环绕、跨日期变更线、升降序坐标、端点和越界。
4. 识别 _FillValue、missing_value、NaN、scale_factor、add_offset 等实际出现的属性。
5. 缺测传播与业务填补分开；通用读层不自动把所有缺测填成声学默认值。
6. 声速剖面尾部处理和观测修正记录规则版本及处理位置。
7. 不再按文件路径长度识别数据源，也不隐式跳到 /root/resources 下的文件。
8. NetCDF 句柄由 RAII 管理；元数据缓存按稳定文件信息失效，并限制条目/内存。
9. 首期集中串行化本模块的 NetCDF C API 访问；跨对象也需正确同步。
   如后续证实所用构建支持更细并发，再缩小锁范围。
10. 不把原静态缓存直接视为线程安全实现；通过多对象并发和替换文件测试验证。

### 11.4 AcousticEnvironmentPreparer 的责任

- 把通用环境剖面转成声学 EnvironmentSection。
- 处理原实现必需的外推点、海面/海底边界、剖面尾部规则。
- 明确高程到正水深转换，先识别陆地，再进行海水深度转换。
- 验证声源/垂直阵有效深度与海底关系。
- 将公开 SI 单位转换成引擎实际要求的单位。
- 保留不同物理量的实际采样轴；只在有明确原行为时重采样。
- 输出所用数据集、月份/时间记录、后备来源、观测应用和规则版本。

准备层不启动 RPC，不访问 DCP Job，也不调用插件框架。

### 11.5 底质参数：待确认项

当前数据目录缺少底质。为使接口和通路可以实施，本计划采用以下**待确认草案**：

- SDK 调用方显式提供常量底质参数，或按断面提供完整底质剖面。
- 参数包含纵波声速、密度、衰减值及明确单位；需要时包含原引擎支持的其他材料参数。
- 未提供必要底质时返回配置错误；不静默套用旧代码某一处默认值。
- 元数据记录底质来自调用方。
- 用合成底质验证求解和分布式链路。
- 原流程数值验收需要原有效底质数据，或在两边注入完全相同底质后的可审计基线。

如果最终选择统一配置常数，只改变参数来源及其记录方式，不能把常数伪装为 data/ 的读取结果。
这一选择在 P0 关闭，文档完成不代表它已经获得用户确认。

## 12 声场求解核心迁移

### 12.1 提取边界

生产库从已经准备好的数值输入开始，到 SectionResult 结束：

~~~text
SectionTask
  → FastAcousticInput：内存参数转换
  → AcousticEngine：传播/波束/垂直阵
  → TransmissionLoss：声强、平滑、幅度处理、dB、统计显示阈值
  → SectionResult：实际坐标轴和自有数组
~~~

TlSolver 的本地接口类似：

~~~cpp
SectionSolveOutcome Solve(
    const SectionTask& task,
    const SolverExecutionOptions& options);
~~~

SolverExecutionOptions 位于 TlSolver 的接口中，包含有界线程数和可选协作停止查询。
AcousticTlExecutor 将平台执行上下文转换为这个本地接口；求解库不依赖 PluginRuntime。

### 12.2 来源到目标映射

| 原实现 | 目标责任 |
|---|---|
| CalTLByFastModelByPtr_Param 的环境查询 | EnvironmentReader + AcousticEnvironmentPreparer |
| 参数装配、单位转换、外推点 | AcousticEnvironmentPreparer / FastAcousticInput |
| 临时 JSON 生成、bhc_interface::from_json | 内存参数入口；JSON 解析留在对照夹具，不进入生产热路径 |
| FastAcoustic | TlSolver + TransmissionLoss |
| run/trace/step/influence | Engine 对应私有文件 |
| boundry、sspMod、AttenMod | Boundary、SoundSpeed、Attenuation |
| pchipMod、splinec | Interpolation |
| tx_vertical_array | VerticalArray |
| bhc_params/paramsBase | EngineParameters 及所需私有参数类型 |
| CalTLFast 的统计显示阈值 | TransmissionLoss |
| TaskClient、上传状态、文件导出 | SDK/测试适配或移除，求解库不依赖它们 |

保留来源文件、函数和变更映射，写入 Engine/README.md。
Global 的 fastAfModel/new 目录是可参考的部分设计，不作为已经验收的替代核心。

### 12.3 数值与所有权要求

- 保留压力输出选择、Gaussian 平滑参数、平方根顺序、NaN/Inf 替代、下限和 dB 转换。
- 单源与垂直阵分别选择原实现实际使用的输出。
- 保留显示阈值的中值、标准差、取整和射线数分支。
- 对角度 ±0.1 调整、原 JSON 解析中的 float 转换、深度/距离取整和外推常数逐项建对照。
- 高斯滤波对 1/2 点轴使用完整镜像映射，确保索引有效；原合法大网格的映射和结果保持一致。
  将这类原越界输入的处理归为健壮性修正，不能宣称已经与原非法内存访问结果等价。
- 所有输出坐标直接来自有效引擎参数。
- 变长数据使用 vector/值对象；裸指针只表示借用。
- 替换拥有资源的 new/delete、VLA、固定 100 层和全局共享临时缓冲。
- 数组尺寸乘法在分配前做溢出和容量检查。
- 不使用经纬度/方位拼接的共享临时 JSON 文件，避免并发串扰。
- 计算中的线程、缓冲与停止状态由一次求解对象管理，任务之间不共享可变算法状态。

### 12.4 并发资源

原外层方位并行改为 DCP 分发；插件处理一个完整断面。

- 插件 maxRunning 与每次求解线程额度共同受 CPU 配额约束。
- 首个可验证版本使用单实例单任务，优先建立数值基线。
- 后续通过测量选择多实例或单实例多任务，不依赖 hardware_concurrency 自动放大并发。
- 避免外层 OpenMP、内层线程池、插件 maxRunning 同时无约束相乘。
- 内存准入覆盖射线数量、接收点、垂直阵及中间声压。
- 协作停止只在引擎安全检查点生效；没有检查点的阶段只能等待或由监督器终止进程。
- 线程数改变导致的浮点规约差异必须纳入数值测量。

### 12.5 第三方依赖

原核心对照构建已验证 Eigen 3.3.8 与 nlohmann/json 3.11.3；DCP 当前 JSON 依赖为 3.12.0。
生产入口、依赖版本及精度转换必须通过 P4 数值对照，不能仅凭编译成功视为等价。
环境读取需要 NetCDF；通过 Conan 声明和固定版本，必要时补最小本地 recipe。

P0/P4 核对完整编译依赖闭包，记录版本与随包许可材料：

- Eigen 用于现有数学表达，不为了形式改写其全部数值代码。
- nlohmann/json 为现有依赖；生产内存入口应消除临时文件，但不把这等同于已去除全部 JSON 类型。
- boost 仅为查询硬件线程时可由标准库/显式额度替代；其他引用须按真实依赖判断。
- 不整体复制 Global 的构建目录、全部 Eigen 示例或无关射线/混响导出代码。
- 新库及传递运行依赖由包清单验证；SDK 不因依赖遗漏而要求用户复制 Global 运行环境。

## 13 CMake、依赖与模块使用

### 13.1 目标划分

| CMake target | 形式 | 主要依赖 |
|---|---|---|
| dcp_environment_types | INTERFACE | 业务值类型、标准库 |
| dcp_environment | STATIC | environment_types、NetCDF |
| dcp_acoustic_types | INTERFACE | 声场值类型、必要环境值类型 |
| dcp_acoustic_preparation | STATIC | acoustic_types、environment |
| dcp_acoustic_engine | STATIC | 私有引擎、Eigen、经核定的依赖 |
| dcp_acoustic_solver | STATIC | acoustic_types、acoustic_engine |
| dcp_protocol_acoustic_v1 | STATIC，生成代码 | protobuf |
| dcp_acoustic_codec | STATIC | acoustic_types、protocol_acoustic_v1 |
| dcp_acoustic_sdk | SHARED，输出名 dcp_acoustic | preparation、codec、HTTP 客户端、必要基础库 |
| dcp_plugin_runtime/rpc/app | STATIC | 窄平台合同、v3 RPC、配置与日志 |
| dcp_acoustic_tl | EXECUTABLE | plugin_app、solver、codec |
| dcp_model | EXECUTABLE | plugin_app、ModelPackage/ModelLibrary、动态库加载支持 |

types 目标仅用于传递真实共享头文件，不增加单字段类型包装。
所有链接进 SDK 的静态库启用 POSITION_INDEPENDENT_CODE。

### 13.2 依赖方向门禁

~~~text
SDK       → preparation → environment → NetCDF
SDK       → codec → acoustic business protobuf
Builtin   → solver → engine
Builtin   → codec
Builtin   → plugin framework
Model     → plugin framework + external library adapter

Master/Worker → platform execution types + platform RPC
~~~

必须验证：

- SDK 不链接 TlSolver、插件可执行实现、Master 或 Worker。
- TlSolver 不链接 NetCDF、HTTP、brpc、TaskClient、Global 服务。
- Model 不依赖 acoustic/environment。
- Worker 不依赖 ModelLibrary、AcousticTlExecutor 或引擎。
- 平台纯 core 不依赖 protobuf、brpc/bthread/butil 和线程实现。
- Master/Worker 的运行依赖不因声场 SDK 增加 NetCDF。
- acoustic protobuf 只被业务 codec 的实现消费。
- 所有 Proto 使用统一生成入口和 protobuf::protoc，禁止重复生成同名符号。

内部 RPC 目标升级为 dcp_protocol_*_v3，同时更新依赖检查器识别规则。
手写目标保持 dcp::warnings；生成代码的告警豁免仅作用于生成目标。

### 13.3 模块如何被使用

仓库内部程序可以直接链接业务库：

~~~cmake
target_link_libraries(environment_tool PRIVATE dcp_environment)
target_link_libraries(local_solver_test PRIVATE dcp_acoustic_solver)
~~~

外部用户安装 SDK 后只使用公开目标：

~~~cmake
find_package(DcpAcoustic CONFIG REQUIRED)
target_link_libraries(my_application PRIVATE dcp::acoustic)
~~~

公开头入口：

~~~cpp
#include "dcp/acoustic/AcousticClient.h"
~~~

DcpAcousticConfig.cmake 只导出公开 SDK 及其必要消费要求。
Conan 缓存路径、源码绝对路径、私有 Engine 头和环境内部头不能泄露进安装接口。

将来把某个本地 SDK/业务库接入 DCP 时，可以增加 PluginExecutor 适配实现；
本次远程声场 SDK 不能被叶子声场插件调用来再次派发相同任务，否则形成递归调度。

## 14 配置、打包、安装与运维

### 14.1 配置责任

共享平台配置继续用于 Master/Worker/Standalone。
每个插件实例通过独立 YAML 配置启动，不把 dcp.yaml 作为外部 Model 元数据替代品。

插件实例配置包含：

| 配置组 | 内容 |
|---|---|
| 身份 | instance_name；External 的 plugin_id；内置标识只能校验不能覆盖 |
| 连接 | 本机监听端点、Worker 注册端点、连接超时 |
| 执行 | 最大真实并发、排队数、请求/结果字节、执行期限、停止策略 |
| 日志 | 路径、级别、轮转 |
| 声场专有 | 每任务线程额度、已冻结的数值准备/求解规则版本 |
| Model 专有 | 包路径、由包声明的 ABI、必要且有依据的执行限制 |

Model 名称、版本、动态库与导出符号从原 model_info.json 读取；
DCP YAML 只记录接入和运维配置，不复制一份可能漂移的算法元数据。

Master 结果配置包含：

- 结果受管目录。
- 总存储预算、输出预留上限、磁盘安全水位。
- 成功结果保留时长、终态元数据保留时长、过期墓碑时长。
- HTTP 上传/下载限制、Job 并发与队列限制。

配置解析在各模块 Options/Config 中完成；App 只负责装配。
容量和 TTL 参数必须有合法区间与交叉校验，不能仅验证单字段为正数。

### 14.2 发布包

| 包 | 内容 |
|---|---|
| dcp-distributed-<version>-linux-<arch>-<mode>.tar.gz | Master、Worker、公共运维工具与平台配置 |
| dcp-standalone-<version>-linux-<arch>-<mode>.tar.gz | Standalone、公共运维工具与平台配置 |
| dcp-plugin-acoustic-tl-<version>-linux-<arch>-<mode>.tar.gz | dcp_acoustic_tl、私有运行依赖、配置模板、安装登记信息 |
| dcp-plugin-model-<version>-linux-<arch>-<mode>.tar.gz | dcp_model、私有依赖、配置模板、外部包导入工具 |
| dcp-acoustic-sdk-<version>-linux-<arch>-<mode>.tar.gz | 公开头、libdcp_acoustic.so、CMake 配置、运行依赖、示例与说明 |

External Model 算法包单独导入，不强行改成新的 DCP 原生包格式。
环境数据独立配置路径，不随 SDK 或计算插件重复打包。

### 14.3 安装布局

~~~text
/opt/dcp/
├── bin/
│   ├── dcp_master
│   ├── dcp_worker
│   ├── dcp_standalone
│   ├── dcp_plugin_probe
│   └── dcpctl
├── plugins/
│   ├── acoustic_tl/
│   │   ├── bin/dcp_acoustic_tl
│   │   └── lib/
│   └── model/
│       ├── bin/dcp_model
│       └── lib/
├── models/
│   └── <安装包目录>/
│       ├── model_info.json
│       └── lib/
├── conf/
│   ├── dcp.yaml
│   └── plugins/
│       ├── acoustic_tl/node01.yaml
│       ├── acoustic_tl/node02.yaml
│       └── model/bellhop01.yaml
├── db/plugin.db
├── data/
│   ├── plugin_runtime.db
│   └── job-results/
├── systemd/
│   ├── dcp-{master,worker,standalone}.service
│   └── dcp-plugin@.service
├── manifests/
├── logs/
└── run/

/opt/dcp-sdk/acoustic/<version>/
├── include/dcp/acoustic/
├── lib/
│   ├── libdcp_acoustic.so
│   ├── private/
│   └── cmake/DcpAcoustic/
├── examples/
└── docs/
~~~

/opt/dcp 是显式传给 --prefix 的最终目录；工具不自动添加 dcp 子目录。
SDK 可以安装在用户指定前缀，不要求固定 /opt。

部署目录中的 acoustic_tl/model 是产物组织；plugin_id 仍是计算实现标识。
外部模型目录名也不作为执行路由。

### 14.4 多实例与可观察性

~~~text
dcp_acoustic_tl --config=<node01.yaml>
dcp_acoustic_tl --config=<node02.yaml>
dcp_model --config=<bellhop01.yaml>
~~~

同一程序可多个配置启动，监听端口和 instance_name 唯一。
instance_id 每次启动重新生成。

现行统一运维入口：

~~~bash
dcpctl start plugin acoustic_tl_node01
dcpctl status plugin acoustic_tl_node01
dcpctl stop plugin acoustic_tl_node01
~~~

这些命令已经实现。dcpctl 从安装清单/实例配置解析可执行文件和配置路径，
不在 Worker 中增加扫描与启动能力，也不继续把所有插件硬编码成两个宿主种类。

运维输出至少包含：

- instance_name、可执行程序名、plugin_id、版本与 source。
- PID、端点、注册状态、真实 running/queued。
- 最近错误、输入/输出拒绝次数、超时后仍运行数量。
- Job 结果存储用量、预留量、清理量和下载失败。

常规日志记录关联标识和规模，不记录完整环境数组、TL 数组和模型输入。

### 14.5 打包脚本改造

保留现有 build.sh/package.sh 入口，增加明确组件选择。
下列命令已支持，包文件名包含构建模式，以区分 Debug 与 Release：

~~~bash
./scripts/build/package.sh plugin acoustic_tl release
./scripts/build/package.sh plugin model release
./scripts/build/package.sh sdk acoustic release
~~~

同时完成：

1. CMake install(TARGETS/FILES/EXPORT) 按组件声明产物。
2. 使用 CMAKE_SYSTEM_PROCESSOR 和构建元数据确定目标架构，不能用打包主机 uname -m 替代。
3. 收集 NetCDF/HDF5 等实际运行依赖闭包；不要把当前机器 /usr/lib 可见视为目标机一定存在。
4. 使用相对 RPATH，检查安装后不依赖 Conan 缓存或源码目录。
5. 保留现有工具链对 OpenSSL/RPATH 的约束，避免全局注入 LD_LIBRARY_PATH 破坏系统工具。
6. 每组件记录文件归属，升级/卸载只操作其清单。
7. 已有实例配置保留，模板使用独立文件或显式差异更新。
8. 不覆盖整个 plugin.db；按事务登记受影响插件/版本并检查冲突。
9. 输出包版本、架构、编译器/libstdc++ ABI、平台 RPC 与业务 schema 要求。
10. 在实际目标架构或合适构建环境中验证依赖；不把本机 ldd 用于证明另一架构包可运行。

## 15 分阶段实施计划

实施按下列依赖顺序推进。每阶段完成实现、调用者、必要测试和现行文档；
阶段中的“提交单元”表示建议的可审查改动批次，实际 Git 提交仍由用户或明确交付流程授权。

~~~text
P0 基线与待决策收敛
  → P1 目录与构建迁移
  → P2 统一插件身份/接口及 Model 纵向链路
  → P3 二进制 Job 与结果存储纵向链路
  → P4 本地单断面求解
  → P5 内置声场插件真实执行
  → P6 环境读取与声学准备
  → P7 公共 SDK 与汇总
  → P8 数值/容量/故障验收
  → P9 打包安装与交付
~~~

P4 与 P6 的业务实现可以在 P0 后独立推进，但集成门禁仍按依赖完成。
本计划不授权自动启动并行子 Agent。

### P0：盘点工作区，冻结原始行为和验收输入

**输入：** 当前工作区、Global 目标源码、data/、本文件。

**工作：**

1. 记录 HEAD、VERSION、未提交文件与已有删除/新增，逐项判断其用途。
2. 核对回退后的 Model/Host 基线和工作区归属；此前试验重构不作为待保留实现，保留无关改动。
3. 固化 ScjsExeNew→CalTLByFastModelByPtr_Param→FastAcoustic 的实际参数。
4. 建立源文件/函数到新模块的迁移清单和完整引擎依赖闭包。
5. 保存原始内存参数、实际坐标和结果的对照夹具；对照工具不得改动原数值路径。
6. 确认观测修正范围单位、实际生效分支、底质来源、显示阈值和垂直阵常数。
7. 核对所有原有效场类型；只将有 TL 输出的模式列入首期支持表。
8. 冻结首批典型输入、线程配置与数值误差判定方式。
9. 确定静态 Schema 新编号及旧登记信息的转录清单。
10. 初测消息/结果量级，给后续链路测试确定合理上限。

**产物：**

- 原行为清单与差异分类。
- 小型可再现数值夹具、数据来源和摘要。
- 底质与观测单位结论，或明确缺失样本清单。
- 依赖、Schema、验收阈值的阶段记录。

**完成条件：**

能够使用明确命令重放至少一个原单断面基线，并知道每个输出字段代表什么。
若旧执行环境缺失，记录阻塞与替代的同输入求解基线；完整原流程验收保持未通过。

### P1：调整源码目录与构建引用

**依赖：** P0 工作区盘点完成。

**范围：** src、根 CMake、测试 CMake、构建/检查脚本、AGENTS.md 和模块 README。

**工作：**

1. 迁移 common/master/worker/standalone 到 platform。
2. 通用插件框架与具体插件目录分开；保持该批次的既有可验证行为。
3. 统一 Proto 生成位置、include 根和 target 依赖。
4. 更新脚本引用、构建产物定位、测试夹具路径和依赖检查器。
5. 建立 modules/sdk 入口和真正需要的类型目标；不创建空的业务框架层。
6. 现行文档只描述该阶段已实现的布局，功能变更仍链接本计划。

**验证：**

既有 common/master/worker/plugin/standalone 相关测试与依赖检查；
若现有工作区本来不通过，先定位与盘点结论对应的直接阻塞，不把它误记为新迁移回归。

**完成条件：**

目标目录下可构建原有正式进程，旧路径引用已经有明确替换结果，
没有通过增加平台循环依赖修复构建。

### P2：统一身份、执行接口，并完成外部 Model 真实链路

**依赖：** P1。

**范围：** platform/common、plugin、master/worker 目录协议、External/Model、身份库工具及测试。

**工作：**

1. 引入 plugin_id、Descriptor、版本/摘要、操作和 schema 描述。
2. 改造静态身份库与唯一 Resolver，转录原有 Model 登记信息。
3. 引入统一 ExecutionRequest/Outcome，删除重复结果约定。
4. 将同步 Executor 与异步 Runtime、RPC、App 分开。
5. 抽出 ModelPackage 与 ModelLibrary，保留 string_ref/cstr 行为和资源释放合同。
6. 完成 dcp_model 程序，注册、Probe、心跳、Worker 报告一起升级到 v3。
7. 完成 Master→Worker→Model 执行和实例隔离；业务输入先使用真实 JSON。
8. 更新运维投影字段，防止调度读投影数据库。
9. 删除由新 Model 纵向测试替代的旧 Host/Model 包装测试。

**验证：**

真实 Model 测试库的两种 ABI、错误输出、异常、空/超限输出、加载失败、停止排空；
同端点重启、旧心跳/迟到失败、多实例和版本不匹配。

**完成条件：**

新的统一链路能够完成外部 Model 调用，且未向 Worker 引入模型加载逻辑。
不能只完成新接口声明就进入下一阶段。

### P3：打通二进制 Job、结果存储与保留合同

**依赖：** P2。

**范围：** HTTP v2、执行 RPC、JobService/Registry/Executor、JobResultStore、测试夹具。

**工作：**

1. 提交输入与结果改为带 encoding/schema 的 bytes，清理 JSON-only 假设。
2. 实现目录、提交、状态和独立结果获取接口。
3. 实现结果写入/原子发布、容量预留、保留期限和过期清理。
4. 实现每跳剩余期限和输出大小上限。
5. 用独立二进制测试 Executor 运行完整链路，不依赖声场算法掩盖传输问题。
6. 固化不重试、接纳未知、结果未知、超时后实际执行未结束的语义。
7. 同时更新 Standalone，通过正式 localhost RPC 验证。

**验证：**

NUL/非 UTF-8 大载荷往返、超限拒绝、容量耗尽、TTL 内获取、过期、
写入失败、下载中清理、迟到回调、Master 重启后旧 Job 的明确行为。

**完成条件：**

二进制字节保持一致，状态查询不夹带大结果，成功结果在承诺期限内不会被容量淘汰。

### P4：提取可独立验证的单断面求解库

**依赖：** P0 数值基线，P1 构建位置。

**范围：** modules/acoustic/Solver、必要类型和数值夹具。

**工作：**

1. 从真实调用闭包提取引擎，保留来源映射和必要依赖。
2. 增加内存参数入口，移除生产临时 JSON 与 TaskClient 依赖。
3. 把 TL 后处理和统计显示阈值一起迁入 TlSolver。
4. 改用动态维度和 RAII；消除任务间共享临时状态。
5. 返回引擎实际坐标和自有数组。
6. 实现有界执行线程设置与必要停止检查点。

**验证：**

固定断面单线程数值对照；相干/非相干及其他已核定 TL 模式；
垂直阵关闭/开启、浅海/深海、距离与深度非整除、维度超限和失败后的资源释放。

**完成条件：**

TlSolver 可在不启动 DCP、不读取 NetCDF 的测试程序中执行，
单断面数值通过冻结基线。这里的本地测试不扩大首期公开 SDK 的产品范围。

### P5：接入内置声场插件

**依赖：** P2、P3、P4。

**范围：** 声场业务 proto、SectionCodec、Builtin/acoustic_tl、运行配置与系统测试。

**工作：**

1. 实现 SectionTask/Result、业务 proto 和 codec。
2. 实现 AcousticTlExecutor 与 AcousticTlMain。
3. 声场描述声明 operation、schema、版本、支持范围和容量。
4. 插件使用通用 Runtime/App 注册和服务。
5. 从固定数值断面开始，通过完整 HTTP→Master→Worker→Plugin→结果获取链验证。
6. 启动多个实例，验证同一实现的不同断面可分发。

**验证：**

codec 往返与坏输入、真实求解往返、不同完成顺序、版本固定、实例替换、
执行超时后真实槽位仍占用、插件无 NetCDF/Global 运行目录依赖。

**完成条件：**

内置插件可独立启动、登记、执行和停止，平台不识别任何声场字段。

### P6：实现现有环境数据读取与声学准备

**依赖：** P0 数据/单位结论，P1。

**范围：** modules/environment、acoustic/Preparation、NetCDF 依赖和数据夹具。

**工作：**

1. 支持 GEBCO、sp_array、WOA 温度、WOA 盐度布局。
2. 实现显式数据源与时间选择、局部读取、经度转换和覆盖错误。
3. 实现实际所需缺测处理、元数据缓存和读取同步。
4. 迁移目标调用链的声学采样、外推、边界构造和观测修正。
5. 实现已确认底质来源；未确认前保留显式输入草案和对应错误，不加隐式默认。
6. 将来源、时间和有效参数写入准备结果。
7. 使用小型裁剪/合成 NetCDF 作为常规夹具；大型 data/ 实测单独登记。

**验证：**

真实文件头与局部窗口、经度环绕、覆盖边界、102 层、
缺测/缩放、文件替换缓存失效、多对象访问、声源落陆地/海底以下、观测修正对照。

**完成条件：**

相同数据选择和断面路径可产生与原目标流程可比较的数值输入，
缺测和越界没有隐式读取其他目录的行为。

### P7：实现公开 SDK、模式规划与结果汇总

**依赖：** P5、P6。

**范围：** include/dcp/acoustic、sdk/acoustic、公开示例和 SDK 测试。

**工作：**

1. 实现 PImpl 客户端、公开输入/输出/错误与单位说明。
2. 一次 Calculate 固定实现版本和摘要。
3. 单源与 ACT/MIX 规划为 N/2N 个子任务。
4. 实现按窗口准备、提交、轮询、下载和汇总，控制最终结果内存。
5. 固定回调线程，隔离回调异常，防止对象重入和借用越界。
6. 失败停止新任务，在总期限内收敛在途并返回不确定状态。
7. 返回实际坐标、真实最小值、显示阈值与完整来源记录。
8. SDK 示例只使用安装的公开头和 dcp::acoustic。

**验证：**

真实 DCP 上的单方位/多方位、ACT/MIX、垂直阵、观测分支；
乱序完成、重复方位、错误关联、网格不一致、回调重入/异常、不同对象并发、
计算期限内返回后无迟到用户回调。

**完成条件：**

外部 C++ 应用使用阻塞 Calculate 完成目标流程，无需知道 Job、protobuf 或插件实例。

### P8：数值等价、容量与故障验收

**依赖：** P7。

**范围：** 数值对照、系统测试、容量 profile、运行指标与阶段报告。

**工作：**

1. 执行两层数值对照，区分准备、求解、序列化和汇总差异。
2. 测量典型/较大/最大支持规模的峰值内存、消息体积与时延。
3. 冻结 SDK 窗口、插件并发/线程、队列字节、结果存储及保留时间。
4. 验证最大支持规模与超限拒绝；不只验证平均数据。
5. 运行停机、插件重启、Worker 重启、Master 重启、磁盘写入失败和网络不确定场景。
6. 执行受影响内存与并发路径的 ASan/UBSan；有实际并发风险时选择 TSan 用例。
7. 明确两个目标架构的验证状态，不把 x86_64 通过写成 aarch64 已通过。

**完成条件：**

所有声明支持的模式有原实现对照，数据/来源缺口明确，
最大支持规模具有可复现预算，超限与故障不会出现假成功或资源提前释放。

### P9：打包、安装消费与最终交付

**依赖：** P8。

**范围：** CMake install/export、package/install/uninstall/dcpctl、systemd、文档和消费测试。

**工作：**

1. 实现 SDK、acoustic_tl、model 组件包与安装清单。
2. 更新平台包依赖和多实例启动配置。
3. 实现静态身份登记、冲突诊断和用户配置保留。
4. 在无源码目录、无 Conan 缓存路径的安装环境中编译 SDK 消费示例。
5. 安装环境启动真实平台和插件，完成一例真实 Calculate。
6. 核验 RPATH、动态依赖、符号导出、架构和 ABI 声明。
7. 验证升级与卸载只影响所属组件，不删除数据和无关模型登记。
8. 更新 AGENTS.md、目录 README、architecture/reference/verification 和示例。
9. 删除已完成替代的旧执行接口、旧宿主目标和陈旧脚本分支。
10. 按明确合并/发布流程执行完整检查；未授权时不实际发布或部署生产环境。

**完成条件：**

交付包能在声明环境中安装、构建消费、完成计算并正确停止；
结果和限制可从现行文档得知，无需阅读历史计划猜测实际状态。

## 16 验证矩阵与执行命令

### 16.1 测试布局和命名

沿用 test/<模块>/<unit|integration|system>/：

- EnvironmentReaderTest.cpp、SectionSamplingTest.cpp、SoundSpeedAssimilationTest.cpp。
- TlSolverTest.cpp、SectionCodecTest.cpp、ResultAssemblerTest.cpp。
- AcousticClientTest.cpp、AcousticTlEndToEndTest.cpp。
- PluginRuntimeTest.cpp、PluginIdentityResolverTest.cpp、ModelExecutorTest.cpp。
- JobResultStoreTest.cpp、BinaryJobEndToEndTest.cpp。
- test/scripts/test_acoustic_sdk_package.py、test_plugin_package.py 等必要脚本合同测试。

target 使用 dcp_<模块>_<名称>_test。
新增 environment/acoustic 模块标签，同步更新 test/CMakeLists.txt、
run_tests.sh、verify.py 及其测试选择合同。已有 plugin suite 名称可保持。

测试通过公开行为验证，不为每个机械包装增加镜像测试。
替换旧抽象时，把对应行为测试迁移到新接口，再删除失去意义的重复测试。

### 16.2 必测行为

| 领域 | 主要用例 |
|---|---|
| 身份 | 非法 plugin_id、重复版本不同摘要、登记冲突、多版本固定 |
| 实例隔离 | 同端点新实例、旧心跳、迟到回调、期望实例失配 |
| Model | string_ref/cstr、释放、错误码、异常、输出上限、库生命周期 |
| Runtime | 容量拒绝、排队超时、真实槽不提前释放、只完成一次、停止回滚 |
| 二进制链路 | NUL、非 UTF-8、大载荷、每跳限制、长度与 schema 错误 |
| Job 存储 | 写入失败、原子发布、预留、TTL 内获取、下载中清理、过期墓碑 |
| 环境 | 四类布局、日期变更线、维度方向、缺测/缩放、102 层、越界 |
| 声学准备 | 单位、外推、海底检查、观测分支、底质来源 |
| 求解 | 原完整后处理、实际轴、显示阈值、阵列、不同线程配置 |
| 汇总 | 乱序、缺失/重复任务、角色、网格不一致、ACT/MIX dB 平均 |
| SDK | 窗口限制、最终内存、期限、回调线程/异常/重入、无迟到回调 |
| 失败 | 提交是否接纳未知、Worker/Plugin 重启、无自动改投/重放 |
| Standalone | 使用相同 HTTP/RPC 和插件进程，无本地计算旁路 |
| 安装 | 公开头消费、相对 RPATH、无缓存路径、组件卸载与配置保留 |

### 16.3 数值验收方法

每个基线用例记录：

- 原源码版本及实际可执行文件摘要。
- 数据文件/裁剪区域摘要、有效底质、观测配置与单位。
- 最终引擎参数、实际坐标轴、执行线程数和工具链。
- 新结果与原结果的最大绝对误差、RMSE、误差分位数和有效值数量。
- displayMinTlDb、minTlDb、ACT/MIX 汇总的独立比较。
- 失败用例的预期分类与资源释放结果。

判定分为：

1. 编解码/原样传输：double 值及关联字段无新增精度损失；规范化编码之外不得丢值。
2. 相同环境、相同单线程构建：优先要求同运算路径精确一致；出现差异先定位，不能随意放宽阈值。
3. 不同线程或架构：先测原实现在对应配置下的重复性，再冻结误差上限。
4. 完整环境流程：坐标与采样差异先单独解释，不能只以 TL 平均误差掩盖错位。

数值阈值在 P0 基线记录中冻结，P8 按该记录验收。
没有原基线或未确定误差口径的项目不能标记“数值等价通过”。

### 16.4 当前已存在的命令入口

以下命令的入口形式已核对。本次文档更新没有执行构建或测试：

~~~bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --suite common
./scripts/run_tests.sh debug --suite master
./scripts/run_tests.sh debug --suite worker
./scripts/run_tests.sh debug --suite plugin
./scripts/run_tests.sh debug --suite standalone
./scripts/run_tests.sh debug --suite scripts
./scripts/run_tests.sh debug --list --suite integration
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
git diff --check
~~~

在每阶段先列出所选测试，确认命中数量和模块，再执行最小充分范围。
多个 --suite 取并集，--regex 在该结果上进一步筛选；空选择不能记为通过。

### 16.5 本计划新增后才可执行的命令

~~~bash
./scripts/run_tests.sh debug --suite environment
./scripts/run_tests.sh debug --suite acoustic
./scripts/run_tests.sh release --suite acoustic
~~~

这些 suite 必须先实现登记和脚本支持，不能在当前环境直接引用为已通过证据。

对应目标构建、安装消费测试以及数值夹具生成器，也需在所属阶段提供真实入口和帮助信息。
计划不伪造当前尚不存在的工具输出或可执行文件。

### 16.6 格式、依赖和发布门禁

- C++17；手写类型/函数 PascalCase，成员和参数遵循 camelCase/m_ 规范。
- 文件 PascalCase.h/.cpp，外部既定文件名按合同保留。
- 头文件使用传统 include guard；不使用 pragma once。
- 4 空格、120 列，include 顺序与 .clang-format 一致。
- 确定性返回普通值，正常缺失用 optional，多种结果使用明确结果类型。
- 不新增无必要 Manager/Factory/Interface；不要只为缩短名称建包装层。
- 不使用裸指针拥有资源、C 数组成员、宏常量和嵌套三元表达式。
- 新公开接口的中文 Doxygen 覆盖单位、错误、所有权、线程和期限。

格式和静态检查按修改文件执行：

~~~bash
./scripts/verify.sh format <本阶段手写文件>
./scripts/verify.sh tidy --mode debug <受影响编译单元>
~~~

尖括号表示实施时列出的实际路径，不是可直接执行参数。
改变 CMake/proto 后先构建，生成正确的编译数据库和头文件。

明确合并/发布时再执行：

~~~bash
./scripts/verify.sh full
~~~

full 的实际失败会阻止后续检查；必须报告未执行范围。
它不替代真实数值、性能、安装和目标架构验证。
已通过且未被后续修改影响的检查不重复运行。

## 17 风险、待确认项与测量项

### 17.1 待确认项

| 项目 | 本计划草案 | 关闭阶段/证据 |
|---|---|---|
| 首期底质来源 | 调用方显式给常量或剖面，不设静默默认 | P0 用户确认；两边有效底质输入一致 |
| 观测修正范围 L 的真实单位 | 暂不根据注释直接定值 | P0 原调用样本与实际修正结果 |
| 可接受数值误差 | 先建立原重复性和单线程基线，再冻结阈值 | P0 阈值记录，P8 实测 |
| 正式消息/结果/内存上限 | 按声明最大任务规模测量 | P0 初测，P8 profile |
| 成功结果保留时长 | 部署显式配置，期限内不提前淘汰 | P8 容量与调用方获取窗口 |
| 外部库工具链与线程安全 | 每个 Model 包按实际声明和测试登记 | P2 ABI/并发测试 |
| 静态库 Schema 新编号 | 基于已发布历史和当前改动分配 | P0 编号/数据转录清单 |
| NetCDF/Eigen 包版本及传递依赖 | 根据实际依赖闭包固定 | P4/P6 构建与安装检查 |

第一项是仍待用户确认的产品输入选择。
数值单位、库 ABI 等是需要源码/样本核实的事实。
其余多数是实现测量项，不需要反复要求用户审批常规工程细节。
这些事项不妨碍完成本设计文档，但未关闭的验收门禁不能被默认当作已满足。

### 17.2 主要风险和处置

| 风险 | 影响 | 处置与验证 |
|---|---|---|
| 旧计划状态或构建缓存被误当作当前实现 | 误判阶段完成或复用错误测试结果 | 以当前源码、重新配置后的测试清单和本阶段实测为准 |
| 只提取引擎，漏掉后处理 | TL 与原结果不等价 | 求解、平滑、dB、显示阈值整体对照 |
| 环境坐标/单位变更 | 输出看似合理但位置或物理量错误 | 先比环境/坐标，再比 TL |
| 原底质文件缺失 | 无法证明完整旧流程等价 | 显式参数通路；缺失基线单列未验证 |
| 大数据多次复制 | SDK/Master/Worker 内存过高 | 全链测量与字节预算，状态/结果分离 |
| 全部断面结果累计 | 有界派发仍可耗尽最终结果内存 | 开始前校验总输出预算 |
| 多层并发相乘 | CPU 过载、时延与内存失控 | 有界实例/任务/线程配额和规模实测 |
| 超时后提前释放 | 悬空引用、dlclose 崩溃、资源超售 | 真实执行和回包状态分开；停止/迟到回调测试 |
| 版本升级期间混算 | 一次结果含不同算法行为 | Calculate 固定版本/摘要，结果回显校验 |
| Model 仅名称同为 TL | 单位、JSON 与语义不一致 | 显式业务适配和数值验收 |
| TTL 内提前淘汰 | SDK 完成后取不到结果 | 接纳预留与保留保证测试 |
| 本机可运行但安装缺库 | 外部 SDK/插件无法使用 | 无源码、无缓存路径的消费和启动测试 |
| 旧目录检查器未更新 | 新目标漏检或错误放行 | 测试分类、依赖检查器和脚本合同同步 |

### 17.3 必须明确的失败边界

- SDK 停止新 Job 提交后，之前已接纳的排队任务仍可能执行；首期没有强制取消承诺。
- SDK 的总期限用于停止新的工作和有界网络等待；阻塞的用户回调和底层文件 I/O 不能被安全强杀。
- Runtime 停止超期时必须报告未排空；执行所有者和动态库保留到真实退出或进程终止。
- 主进程重启、磁盘故障、人工删除受管结果等场景不属于首期正常运行期间的 TTL 保证。
- 请求关联标识不等于去重协议；接纳或执行结果不确定时不自动重发。
- 新平台执行协议直接升级；External Model 的既定 ABI 仍然受支持。
- 首期温盐文件“可读取”不能写成“已经支持经温盐生成声速并完成 TL 数值验收”。

### 17.4 分阶段记录模板

每阶段在本文件或对应现行验证记录中补充：

~~~text
阶段：
实现范围：
实际修改文件/目标：
调用者与文档同步情况：
实际执行命令：
测试命中数量、模式和结果：
数值对照/容量测量：
发现的问题与处置：
未验证或被阻塞的范围：
进入下一阶段的条件：
~~~

“计划完成”与“实现验收完成”分别记录。
未执行测试、只读源码和历史通过记录不能替代本阶段实测。

### 17.5 P0 历史工作区盘点记录（当时部分完成）

2026-10-02 已核对：

- DCP HEAD 与 VERSION 如文首，跟踪文件无内容或暂存改动；未跟踪项为 data/ 和本计划。
- 现行入口仍是 src/common、master、worker、plugins、standalone；目标 platform/modules/sdk 尚不存在。
- Schema v5 的基线登记为 13 个正式 Model 和 demo_model Host；转录时必须保留有效 Model 登记信息。
- Global 关键源码身份及观测范围的实际换算已登记；尚未取得足以证明历史输入单位的请求样本。
- 第 2.4 节已经完成原核心合成基线重放及当前接口的链接闭包核对。
- 尚未执行新 TlSolver 对照、完整原环境流程或全链容量测量；底质输入选择仍待确认。
  P0 不标记完成，P1—P9 均未验收。

本记录只证明工作区盘点和上述源码事实；阶段完成仍需满足第 15 节的全部完成条件。

### 17.6 工作区回退记录

2026-10-02 按用户要求回退提前实施的改动：

- 已恢复源码、CMake、测试、脚本、协作规范和现行架构文档，与文首 DCP 基线一致。
- 已移出新增的 src/platform、src/plugins/External 和 test/acoustic/fixtures 文件；回退前内容保存在仓库外的临时备份中。
- 保留 data/ 与本计划；恢复修改前的文件权限，未修改 Git 暂存区和提交历史。
- 第 2.4 节的原核心取证是独立临时目录中的研究结果；P1—P9 均未验收，后续按本计划分阶段实施。
- 回退验证：git diff --check 与 ./scripts/build.sh debug 均通过；未重新执行测试套件。

### 17.7 重新实施的历史阶段记录

用户重新启用“完成所有实施计划”目标后，从已核对的原基线恢复 P1 的目录迁移和 P0 合成数值夹具。

- P0：保留现有 data/；原核心七组夹具及来源摘要位于 test/acoustic/fixtures，完整环境对照与容量门禁仍待验证。
- P1：正式程序构建通过，63 个既有 CTest 项通过，实际目标依赖检查通过。日志位于 build/verification/P1Resumed*.log；modules/sdk 的真实类型入口随业务合同加入。
- P2：ModelPackage/ModelLibrary 已由正式 ModelExecutor 使用；统一同步 Execute/ExecutionOutcome 已同步 Runtime、Model/Host 过渡消费者和测试，身份由装配层持有。新 plugin_id、Descriptor 与 v3 全链仍待切换。P3—P9 尚未实施，最终完成需逐项通过第 18 节。
- 当前 data/ 无底质文件，首期采用调用方显式输入并记录来源，不提供隐式底质默认值。
- 原观测范围保留实际调用的有效数值，对外距离统一为米；历史输入单位缺失作为来源限制记录。
- P2 包/ABI 阶段：新增 13 个消费者用例通过；正式程序构建通过。统一接口回归 53/53 项通过（P2OutcomeDiagnosticsTests.log）；停止回调重入与排空修正的 3 项回归通过（P2StopReentryTests.log）。所选 9 个编译单元静态检查通过（P2ExecutorTidyFinal.log），仍有提示级命名/复杂度诊断。
- P2 描述合同：新增纯标准库 PluginDescriptor、精确 PluginSelection 和独立 ExecutionPayload 头；注册/RPC 的实际消费切换仍待完成，不能据此标记 P2 完成。
- P2 静态目录工具：schema 6 的生成、登记和显式迁移已通过 16 项脚本行为测试（P2RegistryTestsExtendedRepair.log）。原有名称、版本、停用状态得以保留，旧条目摘要保持未绑定；生产静态库未迁移。
- P2 v3 基础：六份平台 Proto 在统一目标生成；业务字节、schema、原错误码、执行不确定性和实际实例回执使用互斥成功/错误分支。编解码 8 个用例通过，正式程序编译通过（P2V3FoundationBuild.log）。实际生产链仍待整体切换，当前旧 v2 目标仅为迁移过渡。
- P2 Runtime 预算：接纳时记录调用期限，排队期限不刷新；超时不归还实际槽，另保留从算法开始计时的故障看门狗。队列数量和输入字节共用同步边界，已补充 6 个行为回归；相关 7 项 CTest 与独立 adapter 回归通过（P2RuntimeBudgetTests.log、P2RuntimeBudgetAdapterTests.log）。
- P2 身份与插件侧 RPC：schema 6 只读解析新增 7 个用例、真实 v3 Plugin RPC 新增 6 个用例已通过，支持精确发布/摘要与实例隔离（P2ReleaseResolverTests.log、P2PluginRuntimeRpcTests.log）。正式 Main、Worker、Master 与新静态目录的完整装配尚未完成，旧身份入口将在正式链路替代后删除。
- 依赖守卫已覆盖所有版本的 dcp_protocol_*_vN 和执行 RPC codec；13 项守卫测试及实际构建依赖检查通过（P2V3DependenciesTests.log、P2V3DependenciesLive.log）。Descriptor、codec、Runtime 等所选 4 个编译单元静态检查通过（P2V3AndRuntimeTidyRepair.log）；后续新增 RPC/Resolver 单元还需完成检查。
- P2 注册/宿主装配：RegistrationSession 已移入不依赖 brpc/Proto 的 Runtime 目标，App 注入拥有请求的控制面回调；注册客户端和会话通过真实 v3 服务测试。Start 成功表示维护线程已经启动，是否登记通过 IsRegistered 查询；启动/停止等待绑定各自代际，回调在锁外执行。
- P2 组件回归：正式程序构建通过，common/master/worker/plugin/standalone 60 项 CTest 全部通过（P2PluginV3RuntimeBuild.log、P2PluginV3ConsumersTests.log）；所选 8 个 RPC/Resolver/注册会话编译单元静态检查通过（P2PluginV3ComponentsTidy.log）。这些结果属于切换前组件门禁，不等于 v3 正式全链完成。
- P2 通用组合宿主：PluginHostApp 与 PluginProcessOptions 已实现并由真实服务消费者验证，7 个生命周期用例通过，包括失败回滚、不同来源共享执行协议、显式 maxQueued=0、锁外停止、保留未排空执行器并拒绝重启（P2PluginHostCompositionTests.log）。所选 3 个编译单元静态检查通过（P2PluginHostCompositionTidy.log）。
- ModelExecutor 不再持有或访问任何静态身份，仅加载已校验 ModelPackage、执行业务适配并返回声明 schema；旧 Main 的身份验证暂移到装配层，新 dcp_model 入口正在接入。CLI 旧错误字符串的断言已同步新装配错误，修正后门禁通过（P2ModelAssemblyTestsRepair.log）。


- P2 Model 正式入口：`dcp_model` 已支持 inspect、schema 6 显式登记后 verify 以及统一宿主服务模式。9 个 CLI 行为用例通过（P2ModelProcessCliTests.log），新增元数据 NUL 校验，避免 C 路径/符号截断与摘要描述分离；ModelExecutor 的身份装配回归修正后 3/3 项通过（P2ModelAssemblyTestsRepair.log）。
- P2 Worker 描述路由：核心按精确发布、操作、schema 和输入/结果字节预算选择活实例，保留独立容量 profile；展示名与实例容量不参与同版本定义冲突。6 个新行为用例及 3 项相关 CTest 通过（P2WorkerReleaseCatalogTests.log）。
- P2 Worker v3 组件：注册、Probe、续租、任务接纳和异步转发已由真实双跳 RPC 验证，8 个用例通过（P2WorkerPluginExecutionTestsRepair.log）；注册提交通知已移至票号锁外，计算完成权使用同一同步边界领取一次，转发保留诊断和执行不确定性。
- P2 实际 Model 进程：8 个进程消费者用例通过（P2ModelWorkerV3TestsRepair.log），其中两种 ABI 使用真实 Worker 注册和执行服务。监听就绪不等于完成登记，测试明确等待目录出现实例。新 dcp_model 已纳入生产依赖禁链守卫，13 项守卫行为测试通过（P2ModelDependenciesTests.log）。
- 上述 Worker 结果属于正式组件集成；生产 WorkerApp/MasterApp 的控制面、Master 选择和投影仍待切换。旧类型、v2 入口和旧测试仅为纵向替代期间的过渡，最终删除；P2 仍未完成，P3—P9 尚未实施。

- P2 Master 发布目录：精确发布、操作和单个容量配置的选择新增 6 个核心用例通过（P2MasterReleaseDirectoryTests.log）。运行投影增加 Worker UUID 和独立描述配置，事务回滚与过时 sequence 的 2 个新用例及相关 3 项 CTest 通过（P2MasterDescriptorRuntimeTests.log）；当前 Schema 4 暂存新旧表，最终收尾删除旧投影表与 API。
- P2 正式控制链：MasterControlRpc 与 WorkerProbe v3 的 7 个用例通过（P2MasterControlV3TestsRepair.log）；MasterSession 已报告完整描述、校验双向版本，并串行化初始注册期间的 Stop。会话 13 个用例通过（P2MasterSessionLifecycleTests.log），包括两个独立容量配置与完全相同描述去重。
- P2 正式应用：MasterApp/WorkerApp/Standalone 已使用 v3 控制和执行组件；WorkerApp 与 Standalone 生命周期相关 2 项 CTest 通过（P2FormalAppsV3LifecycleTests.log），涵盖满载时控制面存活、滚动实例 Channel 收敛和启动回滚。
- P2 Model 全 RPC 消费：11 个真实进程用例通过（P2MasterModelProcessTests.log），新增 Master→正式 WorkerApp→dcp_model 两种 ABI、实际发布/插件 UUID 回执、原错误码与独立诊断、超时保留真实算法槽；关闭运维投影后仍可选择并计算。
- 当前新协议的控制、执行和 Model 实际消费者已通过；北向旧 Job/HTTP 仍待 P3 统一替换，旧身份、宿主和投影代码的清理与最终消费者门禁未完成，P2 不标记完成。P4—P9 尚未实施。

- P2 所选 16 个编译单元静态检查的阻断项已修正；对受影响的 3 个测试单元重检通过（P2FormalControlV3TidyRepair.log），修正后的运行投影、正式 Worker 与真实 Model 进程 3 项 CTest 通过（P2FormalControlTidyRepairTests.log）。事务失败测试采用真实 SQLite 触发器，避免用越界枚举制造未定义行为。
- P3 已开始：JobResultStore 的 11 个行为用例通过（P3ResultStoreTests.log），覆盖不透明二进制、预留容量不足、不提前淘汰、下载期间逻辑清理、下载并发、超限/写入失败、磁盘水位、独占目录跨读取生命周期、启动孤立文件清理与截断文件读取失败。尚未由新的 Job/HTTP 生产链消费，不据此标记 P3 完成。

- P3 正式纵向链已实现：HTTP v2 原始载荷提交、状态/下载分离、Job 接纳预留、原子结果发布、显式 TTL、下载租约、过期与重启边界均由 MasterApp/WorkerApp/PluginHostApp 消费。1 MiB 非 UTF-8/NUL 载荷通过两个真实 RPC 跳和 HTTP 下载保持一致。
- P3 正式构建入口通过（build/debug/P3CanonicalBuild.log）。所选 24 项 CTest 初次为 23 通过、1 个旧 Standalone 脚本失败；迁移该脚本到 schema 6、dcp_model 和 HTTP v2 后单项重检通过（P3StandaloneProcessV2Tests.log），不把初次失败日志记为全部通过。
- P3 JobTable 6、JobRegistry 8、JobService 7、JobExecutor 8、ResultStore 12 个行为用例通过；真实 Model 进程消费者共 14 个用例通过，增加两种 ABI 的正式 HTTP Job/下载和错误 17/诊断验证。Master HTTP 7、错误流 8、系统 4 个用例已通过。
- P3 所选 19 个编译单元静态检查的 2 项完成回调所有权错误已修正，受影响单元重检通过（P3JobTidyRepair.log）；随后 4 个正式消费者/JobService 单元检查通过（P3RemainingConsumersTidy.log）。目标依赖守卫与测试分类工具合同重检通过（P3TargetDependencies.log、P3ScriptConsumersRepair.log）；工具合同首次失败的旧 Model 路径已经同步。
- P3 当前保证正常运行期间已成功发布结果在声明 TTL 内可获取；清理失败保留物理容量并拒绝新预留，目录恢复后的重启清理已验证。未授权生产部署；旧 v1 脚本/Host/v2 过渡目标仍需在最终收尾移除，不宣称所有旧消费者已切换。

### 17.8 声场、环境与 SDK 的历史阶段记录

- P4：独立内存求解库和最小引擎已迁移；最初七组基线的完整 TL、实际轴、最小值和显示阈值逐值一致。线程、停止、薄网格和动态 102 层已有行为测试。原核心提取来源映射见 Solver/Engine/SourceManifest.json。
- P5：`dcp_acoustic_tl` 使用统一宿主和声场业务 protobuf v1；通过 HTTP v2、正式 Master/Worker 和真实插件进程验证。双实例有不同 UUID；插件不读取 NetCDF、不依赖 Global 目录。
- P6：Conan 固定 Eigen 3.3.8、NetCDF 4.9.2、HDF5 1.14.6 和已有 zlib 1.3.2。四类真实文件均完成局部读取；缩放/缺测、维度重排、文件替换失效、经度环绕和多对象读取通过。观测修正的 21 个值与独立原源码夹具逐值一致。源码环境与数据文件未修改。
- P7：公共阻塞 SDK 已构建；固定一次调用的精确版本和摘要，按窗口准备/提交/轮询/下载，ACT/MIX 逐点 dB 平均，保留重复方位并返回自有数组。回调只在调用线程运行，同对象重入返回 Busy。失败后停止新增派发、收敛已知在途，不重试不确定提交。
- 正式 acoustic 专项 7/7 CTest 通过（P7SdkAllTests.log）；新增公开 SDK 真实消费者 4 个用例、HTTP 故障/选择 7 个用例和规划/乱序汇总 4 个用例。首次静态检查发现初始化与 optional 访问问题，修正后重检仍待完成，不记作通过。
- P8 新增 11 组原核心夹具；24 个求解器用例和 4 个准备用例通过（P8NumericalBuildTests.log），包含吸收、边界和多个波束；原 g/b 通过原公共 setter 选择，SGB 使用原 JSON 实际识别值，避免把被忽略选项误记为基线。六组 GEBCO/直接声速地理采样索引和标签距离轴与独立原源码完全一致。
- 原 1D PCHIP 对照工具中，插桩与第二次未插桩调用结果不一致，不能证明该分支重复性。公共 SDK 的二维环境使用原 Quad 分支，此限制单列；完整原 ScjsExeNew 的 TaskClient/底质自动查询部署流程未验证，首期显式底质计算链已验证。
- P9 已开始 SDK 安装：独立 CMake 消费者仅需 `find_package(DcpAcoustic)` 和 `dcp::acoustic`。安装副本带私有依赖和相对 RPATH，符号只导出 AcousticClient；初次消费者间接 HDF5 链接失败已修正。独立构建与动态加载通过（P9SdkConsumerRepair.log），实际安装 SDK 计算、组件打包、旧接口收尾和最终全套验证仍待完成。

### 17.9 当前实施与交付结论

- P0/P4/P6：原核心夹具扩展为 18 组 TL；原程序每组独立运行 3 次，与新夹具逐值一致。
  6 组真实 GEBCO/直接声速采样和 21 个观测值独立重放通过。重放源码、54 个原文件摘要、
  6 个测量模板摘要与执行报告可重复核对，不以新求解器生成原基线。
- P1/P2：platform/modules/plugins/sdk 结构、统一执行合同和 v3 控制/执行链已落实。
  旧 Host、IPlugin、v2 RPC、数值身份及路由入口已删除；Model 保留外部原格式，由 External/Model 适配。
  plugin.db 使用 schema 6；plugin_runtime.db 使用 schema 5 单向运维投影。
- P3/P5/P7：HTTP v2 Job 与独立声场 v1 字节协议贯通，固定发布和实例回执，有界窗口和结果存储。
  SDK 为加载在调用方进程的共享库，仅经 DCP 计算；安装消费者实际 Calculate 已通过。
- P8：五组独立最大规模 profile 与真实环境 ACT 的 10 任务、窗口 4 测量通过。
  数值、时延、消息和峰值内存口径见 verification.md，不能组合各项最大值或声称 RSS 硬上限。
- P9：五组件包、组合安装、原 Model 包导入、相对运行依赖、独立 CMake 消费和定向卸载已通过。
  最后源码修正后的 Debug/Release 五组件实际消费均通过，证据为两个构建目录的 FinalPackageConsumer.log。
  安装使用完整最终前缀；dcpctl 按清单和实例配置定位程序，通用 systemd 实例单元只执行指定配置。
  不覆盖用户配置、数据、外部模型或无关登记；生产库和生产服务没有变动。
- 本轮两轴审查发现并修复：单源误用观测、下载解码临时内存漏算、公开告警缺失、
  安装状态路径链接逃逸、启动记录失败遗留进程。修正后的 11 项专项 CTest 已通过。
  后续复查发现准备阶段复制了未使用的观测数组，改为借用输入并显式控制观测生效；
  显式底质数组在文件读取前检查容量。两轴审查复核均无剩余阻断项。
  告警有数量/长度限制，随任务与结果贯通；配对角色的来源与告警必须一致。
- 总结果预留采用 (任务数 + 4) × 保守单角色字节，另在下载前限制实际单任务字节；
  真实运行槽、队列字节和结果存储预算分别管理。失败不重试，超时不承诺算法已经结束。
- Debug/Release 全套各 70/70 通过；最后变更的消费者在 Debug 中分别复查 11/11、7/7，
  在 Release 中复查 18/18。242 个涉及文件格式通过，130 个涉及编译单元的静态检查
  在修正后通过；实际初次失败、修正与重检日志均保留，不用重检结果改写初次结果。
  ASan/UBSan 所选 9/9 通过；SDK HTTP 使用公开 Get/Post 入口建立请求时钟，
  brpc 保留池对象仅按 Server::StartInternal 精确抑制，边界和匹配数量见 verification.md。
  Debug/Release 的实际依赖隔离检查均通过。全仓格式检查的四个旧 Bellhop 测试文件未被本次修改，
  作为范围外历史问题保留，不能把该全仓检查表述为通过。
- 五组件安装包同时包含当前架构、接口、声场 SDK、实施计划和验证报告，
  当前架构文档引用的验证报告随包提供。
- 已知范围：温盐仅读取，声速直接输入，底质显式指定；未运行原 TaskClient/自动底质部署。
  原 1D PCHIP 重复性未证实；SDK 二维使用 Quad。经度 0 接缝首列规范化作为明确偏差登记。
  aarch64 尚未实机验证，不能用本机 x86_64 结果证明其可运行。

## 18 完成交付检查表

### 18.1 架构与接口

- [x] 四层源码结构与职责落实，environment/acoustic 同级。
- [x] dcp_acoustic_tl 与 dcp_model 有独立程序名，共用 PluginHostApp/Runtime。
- [x] Worker 不加载、扫描或拉起算法。
- [x] 统一 PluginExecutor/ExecutionOutcome，Model ABI 封装在 External/Model。
- [x] plugin_id、版本、来源、运维名和 instance_id 的职责清楚。
- [x] 静态登记与实时目录分离，运维投影不参与调度。
- [x] 旧目录与接口在替代行为验证后收尾，不保留两套生产执行链。

### 18.2 声场与环境

- [x] 单源、ACT/MIX、垂直阵、观测生效分支都有对照。
- [x] 实际坐标、TL、真实最小值、显示阈值分别验证。
- [x] 温度/盐度读取与声速求解输入范围表述准确。
- [x] 底质显式输入及单位明确，原自动查询基线缺失没有被掩盖。
- [x] NetCDF 局部读取、缺测、覆盖与 102 层动态维度通过验证。
- [x] 求解库不依赖环境 I/O、TaskClient、HTTP 或 Global 部署目录。
- [x] 目标调用闭包引擎和后处理已迁移；受影响内存与并发路径通过最终专项验证。

### 18.3 执行与生命周期

- [x] Calculate 阻塞接口、回调线程和对象生命周期有公开说明。
- [x] 有界 Job、总结果内存和失败后收敛经过实测。
- [x] 一次调用固定实现，乱序结果正确归位。
- [x] 二进制全链贯通，状态与结果分离。
- [x] 结果成功发布、接纳预留和可获取期限有行为测试。
- [x] 超时不释放真实执行槽或动态库，不产生迟到用户回调。
- [x] 无隐式重试、跨版本回退或同名能力自动替换。
- [x] Standalone 与分布式使用同一正式执行链。

### 18.4 构建与交付

- [x] C++17、命名、中文接口注释、涉及文件格式及窄 target 依赖符合仓库规范；历史全仓格式问题另列。
- [x] Proto 单入口生成，生成代码豁免不扩散。
- [x] SDK 安装头和 dcp::acoustic 可以被独立 CMake 项目消费。
- [x] 包内依赖、RPATH、ABI、x86_64 架构和配置保留验证完成。
- [x] plugin.db 登记无整体覆盖，组件升级/卸载不影响无关内容。
- [x] 当前架构、接口、配置、部署、验证文档与实现一致。
- [x] 验证报告列出实际命令、结果、未覆盖范围和剩余限制。
- [x] 发布/部署只在明确授权的交付流程中进行，本任务仅在测试目录验证。

---

## 本版文档核对记录

本次完成了工作区状态、相关模块 README、当前架构/接口/验证约定、构建和测试入口、
Global 目标调用链及 data/ NetCDF 文件头的只读核对；随后在独立临时目录完成第 2.4 节的原核心取证。

本文件同时记录设计、历史阶段和当前实施状态。原实现数值重放、真实环境读取、正式计算链和
安装消费均已执行；最终门禁、范围外历史问题及未验证架构以 docs/verification.md 为准。


## 19 内存求解模块重构（2026-10-03，已完成）

目标为 `TlSolver::Solve(SectionInput, SolverControl)`，收拢数值校验、转换、线程、预算及后处理；
协议消息移至 common/Protocol/Acoustic，文件准备移至 SDK。公开 SDK、v1 字段和原核数值保持兼容。
不新增算法、后端、公开 API、远端取消，不修改版本或发布登记；保留任务开始前的工作区改动。

- [x] 阶段 0：Debug 声学与环境 9/9 基线通过；旧 v1 输入/结果样本与 SDK 符号已保存。
- [x] 阶段 1：纯数值合同、独立 Codec 目标与共享坐标/有效参数规则。
- [x] 阶段 2：单一求解入口与私有转换，输入/执行预算及停止行为。
- [x] 阶段 3：消息/准备迁移、SDK 单环境编码、轻量预期结果。
- [x] 阶段 4：依赖门禁、安装/符号/原实现重放、Debug/Release、静态分析及 Sanitizer。

阶段依赖按上述顺序；主要风险为浮点顺序、移动后的引擎借用、双角色来源关联及峰值预算。
每阶段构建相关消费者并运行相关测试；最终实际命令、选中测试及未覆盖范围记录到 verification.md。
本节的新验证取代不了旧证据的范围，旧数值夹具不重录，1D PCHIP 限制继续保留。


阶段 3 记录：扩展回归后 Debug 声学/环境 10/10 通过。首次迁移测试有一项 ACT/MIX 本地对照
仍传单源模式，修正对照请求模式后受影响 2/2 及整套 10/10 通过，没有重录原核期望。
当前目录和职责以 architecture.md 与模块 README 为准，第 19 节以前保留为原集成阶段记录。


阶段 4 完成：Debug/Release 主验收、双配置安装与 6 项导出符号对比、31 个编译单元静态分析、
58 个文件格式、ASan/UBSan 11/11 与最终受影响 4/4、独立原实现 18×3 TL/6 采样/21 观测均通过。
两路只读审查的门禁证据缺失检查和环境说明旧路径已修正；最终实际命令、初次失败与未覆盖范围见
[本轮验证记录](verification.md#2026-10-03-内存声场模块重构验证)。没有剩余本轮实现事项；
环境模块对公共声学值类型的既有反向依赖仍作为独立后续问题，未扩展本次数据模型改造。

提交收尾：按用户后续要求清理空目录和字节码缓存，按清理、v1 兼容夹具、功能重构、
依赖门禁、验收文档五步提交。合同、求解入口、消息和 SDK 消费者合并为一个完整功能提交，
避免中间版本出现接口不匹配；不纳入任务开始前的 AGENTS.md 修改、plugins/README.md 删除和本地数据。

## 20 声场插件后续优化实施方案（2026-10-03，已批准实施）

本节接续第 19 节已完成的接口收敛，用户已批准本轮整改并要求按阶段提交。

实施顺序固定为：PCHIP 修复 → 求解所有权 → 分配预算 → SDK 角色规划 → 环境独立 →
持续端到端回归 → 完整成本对照 → 最终验收。Linux x86_64 是本轮完成标准；aarch64
实机验证属于该平台发布前的独立条件。阶段完成事实在本节末尾维护，不以方案文字代替验证。

### 本轮实施基线

开始 revision 为 4df85f1；已有文档差异、真实数据和离线依赖缓存均保留。
工作区清单、原文档差异、公开 SDK 头摘要、动态导出符号、Release SDK/求解静态产物及
编译命令保存在 `build/verification/acoustic-remediation-s1drpksg/baseline/`。
旧 18 组数值夹具、v1 二进制夹具和冻结的原实现重放模板不修改。
阶段 0—8 已完成，实际实施与性能结论见本节末尾。完整质量、Sanitizer、原核重放、兼容、真实数据及冻结文档的双配置组件打包复验已通过，按阶段提交；本轮 Linux x86_64 没有剩余实现或验收事项。完成证据来自实际命令和原始记录，不以方案文字替代；aarch64 实机仍是该平台发布前独立条件。
实施开始时确认的缺陷为：合法一维 PCHIP 三点、四点输入通过 Solve 时触发 Eigen 越界断言，已在阶段 1 修复。
原来的“原实现重复性未证实”不足以描述此问题；后续验收必须包含该分支。

### 20.1 目标、约束与设计选择

目标是让声场插件的职责、数值正确性、资源所有权和交付证据都能从一个明确位置理解：

- 插件执行器负责业务消息与执行上下文适配；求解器负责一次完整内存计算。
- 一次求解的输入、原核存储、转换、线程、工作预算与结果形成由一个私有对象维护。
- SDK 的同一份角色规划驱动准备、派发、回执核对、完成计数和 ACT/MIX 汇总。
- 环境读取模块拥有自己的查询及来源值，不再依赖声学 SDK 类型。
- 性能变化必须来自实测并保持已经承诺的数值行为；数值缺陷修复单独说明行为变化。

保持 AcousticClient::Calculate、公开类型真实身份和布局、导出符号、安装方式以及
HTTP v2 / RPC v3 / acoustic protobuf v1 合同。保留当前 Solve(SectionInput, control) 入口，
不新建后端抽象或运行时多态，不新增远端取消，不改变支持规模、自动重试或生命周期语义。
不修改原 18 组数值期望、独立原实现重放模板、发布版本和生产身份登记。
当前环境和离线依赖文件保留；生产部署与发布不属于本轮代码整改。

比较后的设计选择：

1. 保留内存求解模块，内部使用私有 SectionSolve::Run() 集中一次求解的不变量。
   调用者仍只调用 TlSolver::Solve(std::move(input), control)，不接触任何 Prepare/Trace/Reduce。
2. 仅把 Engine 拆成另一个静态库不会减少现有调用知识，因此暂不单独拆库。
   若后续有第二个真实消费者和独立维护责任，独立化对象应是完整内存求解能力及其数值验证。
3. SDK 先在已有 CalculationSession 中集中角色和回执集合规则。
   不先增加一层 NextSubmission/Accept/Finish 门面再保留旧状态；只有形成独立业务所有权后才考虑提取。

拟定责任链：

~~~text
AcousticClient::Calculate
  -> CalculationSession：角色规划、准备、Job 窗口、回执集合、失败收敛
       -> SDK 准备实现 -> EnvironmentReader（独立环境值）
       -> SectionCodec -> HTTP -> Master -> Worker
                                           -> AcousticTlExecutor
                                                -> TlSolver::Solve
                                                     -> 私有 SectionSolve
                                                          -> 原核与 TL 后处理
~~~

这里描述职责，不要求每一行都创建一个新类或文件。


### 20.1.1 SDK 对调用方的极简交付合同

SDK 对外保持“主头文件 + 动态库实现”：

~~~cpp
#include <dcp/acoustic/AcousticClient.h>

// options 与 request 使用主头文件包含的公开值类型。
dcp::acoustic::AcousticClient client(options);
auto outcome = client.Calculate(request);
~~~

- 调用方只需一个主 include；请求、结果、错误、进度等必要公开值类型由主头文件包含。
  为保持源码兼容，既有公开类型头可继续保留，不要求调用方逐个认识内部组织。
- 自有实现交付为 libdcp_acoustic.so；采用现有 PImpl 和隐藏符号。
  CalculationSession、环境准备、Codec、Job 传输、角色和汇总实现全部位于库内。
- 内部静态目标只是构建组织，不单独安装或向消费者导出。消费者不包含 src/，
  不链接 solver、preparation、codec 或 environment 等内部目标。
- SDK 不包含本地 Engine 求解，也不要求应用先调用 Prepare、Encode 或 Assemble。
  调用方负责提供请求和使用结果，动态库完成已经承诺的客户端流程。
- 保持公开头不依赖 protobuf、NetCDF、Eigen、HTTP 或平台运行时开发头。
- “一个 SDK 动态库”不等于“无第三方动态依赖”；必要运行库沿现有安装合同随包私有提供，
  CMake 配置和示例仅是接入便利文件，不是额外业务接口。
- 本轮不把 SDK 改成 header-only，不增加公开模块层级、公开线程池或新的执行入口。

验收以仓库外最小消费者为准：只有一个主 include，只链接 dcp::acoustic，
没有源码树/Conan/第三方开发头，清空外部库路径后仍能编译、加载并完成正式远端计算。

### 20.2 阶段 0：固定当前事实与失败输入（已执行）

- 基线为 4df85f1，完整 revision 及实际命令记录在
  build/verification/acoustic-design-audit-t2xpgjwb/。
- Debug、Release 各运行正式端到端及独立安装消费两个 CTest；各 2/2 通过，
  其中端到端程序各执行 9 个用例。
- Release 实际运行原本禁用的真实环境 ACT 场景：5 方位、10 任务、窗口 4，
  汇总 1509508 个 TL 点；没有因缺少数据而跳过。
- Release 安装 SDK 读取真实 sp_1.nc 与 GEBCO_2026.nc，通过 Standalone 链完成计算。
- 额外通过独立客户端、Master、Worker、声场插件四进程完成真实环境计算；
  三个服务进程正常退出。该验证驱动暂存在证据目录，还不是固定 CTest。
- 公开 Solve 的最小 PCHIP 探针：2 点成功；3、4 点在现有 ASan/UBSan Debug 产物上
  触发 Eigen 索引断言并以 SIGABRT 退出。表现是断言失败，不能写成 ASan 堆报告。
- 本阶段未修改生产代码，没有对所有算法分支完成证明。

验收依据：audit-summary.json、runs.json、pchip-probe.json、探针源码与独立日志。
本次端到端成功不覆盖一维 PCHIP：SDK 二维声速使用有效 Quad 插值。

### 20.3 阶段 1：优先修复 PCHIP 数值与内存缺陷

改动范围：Internal/Engine/Pchip.cpp、必要的 SoundSpeed/Spline 调用及求解/协议链路回归。

1. 把当前 2/3/4 点探针变成正式回归，保留先失败的证据。
2. 核对 HDel 的零基索引：左右端点分别使用正确的相邻区间，所有访问必须落在数组内。
   不能用加大数组、补零或降低断言级别掩盖越界。
3. 审核 csWork 所有读取位置的初始化覆盖；当前仅复制首列而 CSpline 读取整行的风险独立验证。
4. 用常量、线性、单调、转折、非等距剖面验证节点值、端点导数、连续性及相应形状保持条件；
   复数声速的实部、虚部处理沿用明确的原方法。
5. 加入同对象重复、独立进程重复和并发求解；添加正式插件接收三点/四点 PCHIP 输入后
   仍能完成下一次普通计算的回归。
6. 在来源清单旁记录原始版本、适配变更和本次缺陷修正；不改写冻结的上游源码摘要。

验收：2/3/4 点及更长输入不崩溃，ASan/UBSan 无问题；已知读取集合的初始化覆盖另用零、有限值和 NaN 污染诊断检查，不能用 ASan 代替，
也不能据此宣称完成全程序未初始化读取检测。独立插值性质与重复性通过，
旧 18 组非 PCHIP 基线保持逐值一致。

数值政策：修复后的 PCHIP 作为明确的缺陷修正，不与含未定义行为的旧输出宣称逐值等价。
若原公式语义仍无法确定，本阶段不能关闭；暂停后续架构搬迁，明确支持决策后再继续。
显式拒绝该分支会改变支持范围，不能作为未说明的兼容修复。

建议提交：fix(acoustic): 修复一维 PCHIP 索引与系数初始化。

### 20.4 阶段 2：统一一次求解的状态与生命周期

改动范围：TlSolver、FastAcousticInput、FastAcousticInputState 及相关求解测试。

- 用仅存在于求解实现中的 SectionSolve 替换“预处理包装 + 对外可变 Impl 状态袋”。
  它拥有 SectionInput、有效参数、原核值成员、工作缓冲和本次执行状态。
- 引擎指针只借用该对象内部稳定地址；该对象不复制、不在运行中移动。
- 转换、射线计算、声压合并、阵列合成、TL 后处理作为该对象的私有行为。
- 删除 TlSolver 对 FastAcousticInput::m_impl 的 friend 穿透和外部状态操作，
  不长期保留新旧两条求解路径。
- 控制器和停止回调只在同步调用内借用；所有线程结束后才能返回。
  std::bad_alloc 继续到运行时边界，停止回调异常、线程启动失败和数值失败明确收敛。

本阶段先保持计算循环、分配时机和预算规则，避免同时改变数值与容量行为。

验收：移动输入、结果独立存活、重复与并发调用、取消/异常后的线程退出；
18 组单线程逐值与既有多线程比较、执行器失败映射和正式链路通过。

建议提交：refactor(acoustic): 集中一次求解的状态与执行生命周期。

### 20.5 阶段 3：工作预算回到实际分配者

改动范围：InputContract、私有求解实现、必要的合同/求解容量测试。

- 共享合同保留物理校验、实际轴、有效参数、规模和最低结果空间等公共规则。
- 成功合同仅含标量，ApplyTo(SolverParameters&) noexcept 只写已计算字段；检查成功后预算，再复制一次参数并应用，最终移动到结果。
- 从共享合同移除引擎转换存储公式；SDK 不再需要知道每深度点 288 字节、
  每地形点 256 字节或固定 65536 字节等实现估计。
- 在求解实现内建立阶段存活表：接管输入、转换存储、线程声压、合并声压、
  阵列场、TL 与平滑临时数组、结果坐标；按实际内部类型、维度、模式计算。
  显式覆盖 DisplayThreshold 的整场 filtered 副本和随 TL 范围分配的 histogram，
  有效参数中的动态阵元副本及 Eigen 预处理临时量，不以一个固定余量替代逐项说明。
- 安全算术、资源计划和实际分配保持在一起，每阶段分配前核对峰值。
  输入按 capacity 而非只按 size 计算；释放顺序必须与预算表一致。
- 保留输入转换容量不足与计算容量不足的不同错误码/插件映射。
  SDK 暂存、总结果、协议字节预算仍各自负责，不合并额度。

验收：零/临界/超限预算、大 capacity 小 size、1—8 线程、垂直阵、
各插值模式、显示统计范围较大的场和停止路径；用分配记录或诊断性计量核对同时存活量。
预算不宣称是操作系统 RSS 硬上限。本阶段不改变浮点累积顺序。

建议提交：refactor(acoustic): 将求解工作预算集中到私有分配计划。

### 20.6 阶段 4：SDK 极简交付与内部角色归位

改动范围：CalculationSession、TaskPlanner、准备实现、ResultAssembler 及其消费者测试。

- 先锁定第 20.1.1 节极简交付合同，确认公开 include 和安装导出不泄露内部目标。
- 单源/ACT/MIX 只生成一次角色规划，包含角色、源深度、观测策略及任务数量。
- 准备、编码、派发、进度计数、回执接收和最终配对都消费这份规划，不各自解释 mode。
- CalculationSession 继续作为整次计算的唯一状态所有者；集中轻量预期结果与已接收集合。
- 收到回执时完成身份、参数、坐标、来源核对及去重；最终只在全部角色完整时形成结果。
- 每方位只准备一份环境，角色依次同步编码；编码后释放大数组，派发后只留轻量合同。
- 保留有独立计算职责的纯函数；删除重复模式判断与仅转发接口，不按流水步骤新增类。

验收：Single/ACT/MIX、重复方位、乱序、重复/缺失角色、篡改身份/来源/参数、
双角色环境只准备一次、预算拒绝、回调重入/异常、失败停止派发与在途收敛、
失败后再次调用；公开 SDK 行为和导出符号不变；一个主头和单个 SDK target 的仓库外消费者通过。

建议提交：refactor(sdk): 统一声场角色规划与回执集合不变量。

### 20.7 阶段 5：解除环境模块的声学反向依赖

改动范围：environment 值和读取接口、SDK 准备转换、测试夹具与依赖门禁。

- 环境模块拥有自己的数据选择、布局和来源记录，描述读取数据所需的领域值。
- SDK 准备处把公开 DatasetOptions 转换为环境查询，把环境来源转回公开 DataSourceRecord。
- 删除环境模块中未实际使用的 BottomMaterial 别名；底质仍归声学输入。
- 公开 SDK 的原类型定义、命名空间和布局保持；不改成指向新环境类型的 alias。
- 声速/水深数组继续在准备边界移动到声学数值容器，不为统一 DTO 引入另一份大矩阵。
- 环境目标删除 dcp_acoustic_types 依赖，门禁同时拒绝直接/传递依赖和声学头包含。

验收：环境独立构建、NetCDF 采样和来源一致、六组采样/21 个观测对照、
SDK 安装消费和符号检查、准备及正式链路通过；门禁有非法依赖失败用例。

建议提交：refactor(environment): 独立读取模型并移除声学类型依赖。

### 20.8 阶段 6：将端到端证据固化为持续回归

- 保留默认小型合成 NetCDF 的正式 HTTP/RPC 测试，确保 CI 不依赖大型全球数据。
- 将本次四进程驱动整理进已有系统测试入口，分别注册 Standalone 和独立 Master/Worker
  的声场 SDK 消费测试；保留真实独立插件、安装 SDK、临时身份库和正常排空检查。
- 真实数据与大规模 profile 单独执行，记录数据来源/版本、实际选中项和是否跳过。
  显式真实数据验收缺少文件必须失败，不能把 skip 当通过。
- HTTP→Master→Worker→Plugin 的数值校验保留独立原核夹具；
  SDK 的 LocalSection 同实现对照用于协议和角色行为，不当成独立算法正确性证明。
- 阶段 1 的 PCHIP 正常执行、插件存活、后续请求成功成为默认回归。
- 保留超时后真实执行槽、停止排空、重复完成、回调异常、结果下载和失败映射的相关验证。

验收：两配置都可独立启动实际进程、从安装 SDK 发起计算、获得自有结果并正常结束；
测试名、命令、数据条件与证据位置明确。新增驱动不得成为另一套生产执行链。

提交：test(acoustic): 固化安装 SDK 与四进程端到端回归。

### 20.9 阶段 7：完整成本与性能验收

先测量，再决定具体优化；不预先承诺性能收益或把结构调整当作提速证据。

- 固定 Release 工具链、编译选项、输入、线程数和运行条件，区分冷启动与稳态。
- 分别记录环境准备、编码/解码、传输等待、完整 Solve 与 TL 后处理，
  同时看端到端时延、吞吐和各进程峰值；不只报告某个小函数的微基准。
- 固定 11×51、256×4096、1024×2048 网格，Solve 的 1D/2D、阵列开关与 1/2/4/8 线程，
  SDK 单源/ACT、阵列开关、窗口 1/4、实例 1/2；启动和稳态分开记录。
- 每版本预热两次、交错测量七次，独立重复一轮；完整 Solve 或对应端到端中位数稳定改善至少 3% 才宣称提速，
  可重复的 3% 以上退化须处理后验收。测得新热点作为后续事项，不扩大算法范围。
- 优先检查实际热点中的不必要复制、重复计算和同时存活数组，再决定是否修改算法实现。
- 每个候选独立对照；保持原有运算精度与累积顺序，不引入 fast-math 或隐式算法替换。
- 沿用既有大网格完整 Solve 中位数改善至少 3% 的采纳门槛，同时检查小任务、内存和链路回退。
  对只改善 SDK 端到端成本的候选，先明确对应端到端指标，不能套用不相关微基准。
- 未达到门槛或收益不稳定的候选不进入生产实现，保留测量与拒绝理由。

验收：数值、内存/容量、完整耗时和统计口径都满足；原来两项被拒绝的候选不默认恢复。
建议提交：每个采纳候选使用 refactor(acoustic) 单独提交并说明具体优化；
没有采纳候选则使用 docs(performance) 提交测量与结论。

### 20.10 阶段 8：完整验收与交付

各阶段先做受影响的最小充分验证并形成可构建提交；最终统一执行：

~~~bash
./scripts/verify.sh full
python3 test/acoustic/reference/ReplayOriginal.py \
    --global-dir /home/ss/workspace/Global \
    --output build/verification/<本轮未使用的独立目录>
git diff --check
~~~

同时完成：

- Debug/Release 声学、环境、平台生命周期、依赖门禁、安装消费和四进程回归。
- LLVM 18 格式和受影响编译单元分析；不因提示级诊断重写数学表达。
- ASan/UBSan 的求解、准备、SDK、编解码、执行器、插件运行时与生命周期验证。
- 单独执行适用的 TSan 检查；第三方/运行环境受阻时保留实际错误，不新增宽泛抑制。
- 若交付包含 aarch64，须在真实目标环境验证构建、加载、数值及实际链路；
  没有目标环境时明确列为交付条件，不以 x86_64 或模拟运行代替实机结论。
- 比较 SDK 导出符号、独立安装消费、旧 v1 帧及未改协议字段。
- README、现行架构、接口、验证记录和来源修正清单同步更新。
- 不把源码内核维护问题、未运行验证、性能候选被拒绝或部署未执行笼统记为“全部优化完成”。

最终完成标准：PCHIP 缺陷关闭；一次求解状态和预算局部化；角色规则有唯一来源；
environment 不依赖声学 SDK；接口/协议兼容；数值修正有独立证据；正式进程链、
容量/异常/生命周期及安装回归通过。剩余平台条件有明确状态和证据。
阶段 1—8 按上述边界分别提交，未通过对应验收不标记该阶段完成。

### 本轮阶段 1 实施记录

PCHIP 左端/右端 HDel 改为 1/n-2，样条节点值复制完整第 0 行；原数学方法不变。
新增公开 Solve 的 2/3/4/7 点与非等距并发回归，以及正式插件处理 PCHIP 后继续计算的回归。
隔离诊断每次创建独立 run 证据目录，测试实际源码的有效系数、节点、一阶连续、端点和
逐分量单调性质，覆盖五种工作区污染并开启 ASan/UBSan。旧原实现模板和来源摘要保留。
具体构建和测试结果见 verification 的本轮实施记录，阶段未通过前不推进状态迁移。

### 本轮阶段 2 实施记录

一次求解已由私有 SectionSolve 独占，原 FastAcousticInput 包装和可变 Impl 状态袋删除。
控制借用、首个线程异常、线程加入和结果存储在本次调用内收敛；预算和数值时序尚未调整。
同线程对照含 72 个原核配置及 16 个修复后的 PCHIP 配置，均与阶段 1 逐值一致。

### 完整整改阶段 3 实施记录

纯输入合同已移除动态有效参数和引擎存储公式。`SectionSolve` 在真实分配位置统一核算输入 capacity、转换矩阵、并行声压、阵列合成及后处理峰值；filtered 和 histogram 分别在实际分配前检查，没有预留最大直方图。
20 个黑盒预算边界和分配记录、Debug/Release 消费者及 88 份严格数值对照通过。详细实际命令、边界变化与未覆盖范围见 `docs/verification.md` 的阶段 3 记录。

### 完整整改阶段 4 实施记录

`PlanTasks(request)` 在文件读取前唯一解释 Single/ACT/MIX 并产生 `TaskPlan`。会话持有角色、观测策略和按任务编号归位的回执槽位，准备、窗口、进度与汇总消费同一计划。来源/实际轴/有效参数仍按预期合同核对；重复及篡改回执不会覆盖已接收值。总结果预留保留原 5/6 倍临界规则，并在数据集 Inspect 后、网络发现前检查。
Debug/Release 的核心、准备、传输、正式链路和安装消费者各 5/5 通过。准备测试漏用的旧合同成员已补齐为 `ApplyTo`；初始构建失败日志保留，不记为通过。具体日志与质量检查见验证记录。

### 完整整改阶段 5 实施记录

环境接口与测试已改用自身的选择和来源值类型，删除反向声学依赖及未使用底质别名。SDK 在私有边界显式转换，读取层不再持有观测状态。测试夹具和实际头闭包也已隔离，门禁验证缺证据和直接/传递非法依赖失败。
Debug/Release 的环境、准备、协议、SDK、安装和正式链路，以及四真实数据源、六组采样和 21 个观测值通过；详细命令及失败修复保留在验证记录。

### 完整整改阶段 6 实施记录

新增安装 SDK distributed 回归与脚本失败路径合同，原 Standalone 名称和默认行为保留。
Debug/Release 各选中 solver、正式 E2E、安装、四进程、脚本合同、插件 runtime/host 共 7/7 CTest 通过。
四个真实数据安装拓扑及两个真实 ACT 专项实际通过，无跳过；服务逆序停止并正常退出。
LLVM 18 格式与 E2E Debug 静态检查通过。确切命令和证据见 verification.md 的阶段 6。


### 完整整改阶段 7 实施记录

固定 Release 身份 `6a5997f` 与 `92a9fff`，Solve、分配、安装 SDK 各 48 项、两轮、每版本 2 热 + 7 实测，各 1728 条；默认容量 576 条。数值、3252 个正式背景窗口及 192 个正式 SDK 退出组校验通过。默认额度两版本均 46 项成功，两个最大网格/阵列/8 线程组合为工作容量失败。

两项 Solve 的双轮退化候选另按同规格完成 72 条独立确认，出现方向变化，没有稳定复现双轮超过 3% 的退化；原负向观察保留。SDK 没有双轮持续退化候选。六个 Solve 与六个 SDK 的阶段归因各实际完成 60 条（36 稳态），包含 HTTP 阻塞、轮询休眠、关联和汇总标签；插桩与跨进程阶段不作为提速证明或相加成端到端耗时。

本次没有稳定整体提速证据，不恢复此前被拒绝的微优化，不扩大算法范围。完整逐项结果、峰值、吞吐、冷启动、事件、运行条件和工具源文见[成本报告](remediation/acoustic-cost-2026-10.md)及便携 JSON。aarch64 实机仍为该平台发布前独立条件。

### 完整整改阶段 8 实施记录

实现 revision `92a9fff`，完整质量接线 HEAD `5b8ff25`。Debug/Release 各 74/74 默认 CTest、依赖门禁、LLVM 18 全量格式与 Debug 静态分析通过；ASan/UBSan 11/11，独立 TSan 求解器 35/35，通过后未改生产实现。

原实现实际重放 18 TL、6 采样、21 观测；最新实现 88 份输出与阶段 1 逐字节一致。两配置 × Standalone/四进程的四次真实安装计算及两次真实 ACT 均通过，无 skip。公开九头、六导出、SONAME、v1 帧/协议与登记源码保持兼容。相关目录没有新增空目录或失去引用文件；旧包装与状态袋已删除，真实数据、离线缓存及历史证据保留。

具体实际命令、结果和未覆盖范围见[验证记录](verification.md#声场完整整改最终质量数值与真实链路复验)。最终文档冻结后的 Debug/Release 组件包各 1/1 实际通过，冻结输入未变化；随后仅补记结果和完成状态。本轮 Linux x86_64 整改与验收完成，按阶段提交，不推送、部署、修改版本或生产身份登记。
