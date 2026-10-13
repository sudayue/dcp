# 声学模块、常驻插件与 SDK 重设计实施方案

> **已合并：** 后续实施和进度统一维护于 [DCP_1012 统一实施计划](DCP_1012_统一实施计划.md)。
> 下文保留合并前正文与历史记录；原状态、阶段编号和入口声明仅用于追溯，以统一计划为准。


日期：2026-10-12。状态：设计归档，业务重构尚未启动。
本文是本次声学整改的实施与验收入口，完整保留本轮讨论已经确认的选择。
本轮授权是保存方案文档，不能将本文中的目录、接口和协议当作当前已实现能力。

## 1. 目标、范围和前置基线

### 1.1 目标

DCP 以常驻 acoustic 插件和分布式执行替代原声学服务。除调用、调度和明确选定的文件冲突处理外，
接收原调用已经拥有的业务参数，采用同样的物理输入和计算规则，生成可被原消费者读取的结果。
ScjsExeNew 是对照参考程序，不是生产模块、运行模式或生产依赖；不复制其 TaskClient、
进程启动、ThreadManager 或硬编码任务目录。

实施范围为 environment、acoustic、acoustic 插件、必要的作者接口适配、SDK、验证消费者、
配置、构建安装和现行文档。Global、CAS、RoutePlan 源码只读使用；提供 CAS 接入示例，
不在本计划中修改正式消费者源码。不同工况同名冲突时，消费者需使用逐工况结果前缀，
该行为是已明确选择的兼容例外。

### 1.2 实施基线与并行工作

编制时 HEAD：`b8c8a7b5e3871e3bc8b55a30edc55cdd47ec0bc1`；项目 VERSION 为 5.0.0。
当前工作区正在按 [公共合同与跨进程协议精简计划](DCP_1012_公共合同与跨进程协议精简实施计划.md)
删除旧 C++ 包装并迁移公共 RPC v10。正式声学实施以该计划验收后的提交为 S0 基线，
记录实际提交、依赖版本、源文件摘要和非空测试选择；不覆盖或回退其在途改动。

本声学计划不恢复 PluginId、ExecutionPayload、BuiltinPlugins、远端探针或生产 RPC v9 路径。
使用完成后的 `ForPlugin(string_view)`、拥有型输入/结果字节和正式 Publish/Fetch/Report 链路。
HTTP 保持 v4。声学业务 protobuf 单独升级 v2，不因此升级公共 RPC 或 Model ABI。

生产默认选择：新 acoustic 发布版本 6.0.0，SDK 首个 ABI 版本 1，声学 protobuf 版本 2，
旧 SCJS 文件版本仍为 1。插件发布版本通过独立 CMake 变量
`DCP_ACOUSTIC_RELEASE_VERSION` 默认 6.0.0 注入，避免改变并行公共整改保持的项目 VERSION。
最终发布流程再统一登记版本、实际程序摘要和安装清单，不在本次保存文档时提交、部署或发布。

## 2. 已确定的架构与依赖

### 2.1 职责

| 职责 | 所属位置 |
|---|---|
| 文件规格、NetCDF 读取、采样、缺测表示、全球回退、底质属性、文件身份与缓存 | environment |
| 环境数据到物理介质、观测修正、阵列配置、单断面求解、场运算及物理结果校验 | acoustic |
| 输入字段解释、默认和单位转换、calType/acType、工况/角色规划、槽位完整性 | acoustic 插件 |
| 分发窗口、预算、进度、取消、期限、实际执行回执和整项结果交付 | acoustic 插件及 DCP 框架 |
| JSON 接入、业务 protobuf 编解码 | 插件请求适配和独立声学协议目标 |
| HTTP 提交/等待/取消/下载、本地旧文件交付 | SDK |

完整任务、工况计划和结果收集状态归插件。modules 不提供 CreateCalculation、
AcceptTaskResult、FinishJob 等任务生命周期接口。声学模块提供真实的物理能力；
平均和裁剪是数值操作，何时执行、使用哪些角色以及是否已经完整由插件决定。

### 2.2 调用链

~~~text
外部消费者 → C++ SDK → HTTP v4 → Platform(control/combined)
                                        ↓ 统一准入、冻结选择、根 Job
                                  acoustic.calculate
                                        ↓ WorkflowContext 子调用
                         Platform 发布并由插件 Fetch/Report
                                        ↓
                                  acoustic.solve_section
                                        ↓ 普通 C++ 调用
                                  acoustic 数值模块
~~~

插件不互相直连发起计算，SDK 不绕过 Platform。Platform 不读取声学矩阵含义、不链接算法实现。
一次原计划建立一个根 Job；该 Job 覆盖全部有序工况。叶单元为
`caseIndex × directionIndex × sourceRole`，继续按方位和角色分发，
单工况也能跨节点计算。环境由准备节点读取；求解实例不需要部署环境文件。

### 2.3 目标目录

~~~text
src/modules/
├── environment/
│   ├── include/environment/Environment.h
│   ├── src/
│   │   ├── EnvironmentReader.cpp
│   │   ├── data/NetcdfData.cpp
│   │   └── sampling/SectionSampling.cpp
│   ├── CMakeLists.txt
│   └── README.md
└── acoustic/
    ├── include/acoustic/
    │   ├── Acoustic.h
    │   └── AcousticTypes.h
    ├── src/
    │   ├── preparation/
    │   │   ├── SectionPreparation.cpp
    │   │   └── SoundSpeedAssimilation.cpp
    │   ├── solver/
    │   │   ├── TlSolver.cpp
    │   │   ├── SectionSolve.*
    │   │   └── engine/...
    │   └── field/FieldOperations.cpp
    ├── protocol/                         # 按最新仓库规定保留源码归属
    │   ├── include/acoustic_protocol/AcousticProtocol.h
    │   ├── src/SectionCodec.cpp
    │   ├── src/CalculationCodec.cpp
    │   ├── acoustic_v2.proto             # 附录 A 的唯一正式定义
    │   └── CMakeLists.txt
    ├── CMakeLists.txt
    └── README.md

src/plugins/acoustic/
├── include/acoustic_plugin/AcousticPlugin.h
├── src/
│   ├── AcousticMain.cpp
│   ├── application/
│   │   ├── AcousticPlugin.cpp
│   │   └── AcousticConfiguration.cpp
│   ├── request/
│   │   ├── CalculationJson.cpp
│   │   └── AcousticInput.cpp
│   ├── calculation/
│   │   ├── AcousticWorkflow.cpp
│   │   ├── CalculationSession.cpp
│   │   └── AcousticCase.cpp
│   └── execution/AcousticExecutor.cpp
├── CMakeLists.txt
└── README.md

src/sdk/acoustic/
├── include/dcp/acoustic/AcousticClient.h
├── src/
│   ├── AcousticClient.cpp
│   ├── AcousticJob.cpp
│   ├── RequestJson.cpp
│   └── FieldFileWriter.cpp
├── CMakeLists.txt
└── README.md
~~~

私有头文件与实现同目录，不向生产调用方公开。目录和文件对应独立职责，
不因函数长度或对称性继续增加 Step、Manager、Factory 或 Interface。
environment 的接口和相关类型合并在 Environment.h；Acoustic.h 包含 AcousticTypes.h，
后者供协议和 SDK 单独复用。取消两个 Contract 功能目录，不建立额外合同运行库。

声学协议虽然物理存放在 modules/acoustic 下，仍是独立 transport 目标：
它不属于 `dcp_acoustic_core`，计算目标不链接 protobuf。
暂不将 proto 移到 plugins，避免违背最新 AGENTS.md 的存放约定。

### 2.4 构建目标

| 目标 | 形式与依赖 |
|---|---|
| dcp_environment | STATIC；公开自己的 include，NetCDF 和私有实现依赖使用 PRIVATE |
| dcp_acoustic_core | STATIC；包含准备、求解、场运算；Eigen/Threads 私有；只使用环境值头，不调用环境读实现 |
| dcp_protocol_acoustic_v2 | 独立 protobuf 生成目标，SOVERSION 2，每个 proto 仅生成一次 |
| dcp_acoustic_codec | 独立编解码目标；只依赖公开值头和生成协议，不链接 acoustic_core 或插件框架 |
| dcp_acoustic_execution | 插件私有业务目标；组合环境、声学、codec 和正式作者接口 |
| dcp_acoustic | 插件可执行程序和加载器 |
| dcp_acoustic_sdk | SHARED，SOVERSION 1；HTTP、JSON、codec 为私有实现依赖 |

SDK 只安装必要的公开请求/结果值头，不安装物理准备器、求解器、Engine 或框架头。
所有手写目标保持 dcp::warnings；protobuf 仅按 DcpProto.cmake 豁免生成代码告警。
原来的 contract/preparation/solver 分库归并到 acoustic_core，JSON 从 modules 移出，
旧 v1 协议仅可作为只读测试参考，不进入新发布的生产调用路径。

## 3. 对象、所有权和公开 C++ 接口

### 3.1 对象分工

- AcousticWorkflow 保存实例配置并实现正式 Workflow 入口，每次调用建立一个 CalculationSession。
- CalculationSession 拥有环境读取会话、源文件身份、有序 AcousticCase、叶关联、编码缓冲、预算和回执。
- AcousticCase 拥有一个工况的有效请求、角色策略、各方位预期物理合同及结果槽位；
  不复制 DCP 的排队、执行、取消和真实退出状态。
- EnvironmentReader 拥有文件读取资源、有界元数据缓存和已读取文件身份；统一进行读取前后及交付前复核。
- 单次 SectionSolve 拥有数值工作区和实际线程，返回前排空；普通结果和失败均不依赖输入对象寿命。
- AcousticJob 拥有远端 Job 关联、必要连接配置及本地结果；任务对象不借用已经销毁的客户端。
- FieldFileWriter 维护本次导出的暂存文件及完成清单，仅清理自己创建的资源。

### 3.2 模块接口合同

接口名称按既有语义迁移，以下能力在公开头中集中声明，具体私有辅助类型不公开：

| 模块能力 | 输入 / 输出 / 失败 |
|---|---|
| EnvironmentReader::Inspect | 数据选择 → 尺寸、布局、身份；不读全三维场 |
| EnvironmentReader::ReadSection | 数据选择与地理断面 → 自有声速/地形/材料属性和来源 |
| EnvironmentReader::VerifySources | 已访问来源 → 正常无失败或 DatasetChanged |
| PrepareSection | 环境值与物理参数 → 自有准备结果、有效参数、告警；不创建任务 |
| TlSolver::Solve | 自有物理输入、SolverControl → 声场或物理/资源/取消失败 |
| CheckSectionResult | 实际场和预期物理合同 → 校验结果，不管理结果槽 |
| AverageFields | 两角色场及指定结果网格 → 原逐索引 dB 平均，缺失外层缓冲沿用 160 |
| CropField | 声场与指定层数 → 原轴前缀及对应行，移动/原地截取，不重采样 |
| MakeConstantField | 声明网格与数值 → 既定填充结果，仅供已确定的合法分支 |

环境类型由 Environment.h 定义。Acoustic.h 可前置声明环境数据对象，cpp 才包含其公开头；
AcousticTypes.h 不包含环境读取对象、任务关联或第三方实现头。
声学标量、向量、矩阵的语义、单位和主序在类型注释中固定，错误采用现有明确结果类型，
不增加统一万能 Result 框架。查询缺失和错误分别表达。

原 source 无效结果属于已经确定的成功数据分支，不改为全任务失败。
准备和求解校验须允许该分支进入正确处理；不能先由新通用有限值/源深限制把它拒绝。
成功 TL 数据必须有限，取消/期限/资源失败不生成声学填充结果。

### 3.3 分发与同步

准备和结果消费串行运行于父 activity，继续使用正式惰性 Call：
每个方位环境读一次，该方位各角色完成准备和编码后才允许派发第一角色。
模块报告自己持有数组的估计和实际容量，插件只按报告核算预算，不反查私有矩阵布局。
窗口默认 4，实际取实例许可和预算允许值的较小者；不建立额外工作线程池。

结果由 (caseIndex,directionIndex,role) 定位；先核对实际发布/操作/实例回执、编码、来源及物理合同，
再接管槽位。重复、未知和错误关联结果失败，不能覆盖已有结果。
首个失败停止新增派发并通过框架收敛在途工作；回调与源字节使用期结束后才归还对应资源。
完成通知、数据完整接收、报告确认与真实退出分别遵循公共框架合同。

FAST/SLOW 原服务运行期限默认均为 100 秒，转为插件部署策略，不增加业务请求字段。
工况期限从该工况首次准备开始计时；叶期限取工况剩余时间及父期限的较小者。
正式作者接口为惰性输入增加拥有型 `PreparedChildCall`（inputData、可选 remainingTimeoutMs）
重载，保留现有 string 重载及默认行为，并贯通已存在的 ExecutionCall/ChildInvocation 剩余期限。
复用正式 RPC v10 期限字段，不另造声学取消/期限协议。

## 4. 外部请求与参数映射

### 4.1 唯一请求形状

入口：`POST /api/dcp/v4/plugins/acoustic/calculate`，Content-Type 为 application/json。
根输入是 `plan + task`；task 是原 getTaskInfo().parameters 的 JSON 内容，保留原字段。
计划字段采用小驼峰且不加单位后缀：

~~~json
{
  "plan": {
    "sourceFiles": {
      "bathymetryFilePath": "/data/bathymetry.nc",
      "soundSpeedFilePath": "/data/sound.nc",
      "sedimentFilePath": "/data/sediment.nc"
    },
    "propagation": {
      "acType": 0,
      "calMonth": 1,
      "directions": [0.0, 90.0],
      "calRange": 10.0,
      "rangeResolution": 0.1,
      "depthResolution": 10.0
    },
    "cases": [{
      "longitude": 120.5,
      "latitude": 20.25,
      "frequency": 1000.0,
      "sonarDepth": 100.0,
      "targetDepth": 150.0,
      "calType": 4
    }]
  },
  "task": {
    "AcousticParamsData": {
      "modelCode": 14,
      "attnUnit": "dB/lambda",
      "attn": "Thorp",
      "surfaceType": "vacuum",
      "bottomType": "halfspace",
      "anglesStart": -89.0,
      "anglesEnd": 89.0,
      "deltas": 0.0,
      "anglesNumRays": 301,
      "runType": "Incoherent",
      "beamType": "B"
    },
    "acoustics": {
      "dataOrigionType": 0,
      "arraymode": 0,
      "arrayangle": 0.0
    }
  }
}
~~~

计划中的方向/经纬度为度，frequency 为 Hz，sonarDepth/targetDepth/depthResolution 为米，
calRange/rangeResolution 为公里。此选择对应原进程参数，进入准备时统一转换成协议规定的米。
内部 Source.depth 是实际角色深度，不与外部 sonarDepth 的名字混用。

原任务参数中的其他字段继续保留，不设置新的全对象未知字段拒绝；
数值字符串转换和缺少路径的处理按参考入口核对。task 是已有原任务 JSON，
不能要求调用方重新组织 solver、array、observation 或准备后的材料数组。
材料数组、datasetId、timeIndex、布局和变量名均由服务内部产生，不作为新增必填业务参数。
缺少当前定义的必要计划量时诊断对应原调用参数，不引入任意 64 方位、频率或距离物理上限；
真实节点、树数量、消息和内存不足按资源错误表达。

### 4.2 原计划到新请求

| ScjsRunner 已有量 | 新字段 | 转换 |
|---|---|---|
| sourceFiles.bathymetryPath | sourceFiles.bathymetryFilePath | 原地形选择 |
| sourceFiles.soundSpeedPath | sourceFiles.soundSpeedFilePath | 原声速选择 |
| sourceFiles.sedimentPath | sourceFiles.sedimentFilePath | 保留入口量，实际材料按资源规则选择 |
| propagation.azimuthsRadians | propagation.directions | ×57.2957795130823208768 |
| maximumRangeMeters | propagation.calRange | ÷1000 |
| rangeResolutionMeters | propagation.rangeResolution | ÷1000 |
| depthResolutionMeters | propagation.depthResolution | 不转换 |
| propagation.model | propagation.acType | 保留编号 |
| calendarMonth | propagation.calMonth | 保留 |
| cases[].longitudeDegrees/latitudeDegrees | longitude/latitude | 保留 |
| cases[].frequencyHz | frequency | 保留 |
| cases[].sourceDepthMeters | sonarDepth | 保留，不能据名字当作单源求解深度 |
| cases[].receiverDepthMeters | targetDepth | 保留 |
| cases[].calculationMode | calType | 保留 |
| task.parameters | task | 原 JSON 原样传送 |

原 ParallelCal 使用 std::to_string 写命令行，随后原进程 stod，所有浮点参数和方向
经过六位小数转换。CAS 接入示例必须在上述单位转换后执行相同数值格式化/解析，
物理对照同时冻结转换后的数值；SDK 不对已经规范化的数值再量化。
其他调用方传入的是其对应原进程实际接收值，不强制所有调用额外丢失精度。

原 argv1..21 依次为 bathy、sound、sedi、方向数、方向列表、RangeResolution、freq、
acType、calType、month、range、sonar_deep、tar_deep、lon、lat、taskId、serverIp、
serverPort、DepthResolution、tarDepbeg、tarDepend。
方向数由 directions 长度内部推导。taskId/任务地址由原 JSON 和 DCP 关联机制替代；
tarDepbeg 只影响输出格式，迁移到 SDK 导出选项，默认 BIN；tarDepend 不增加新的物理含义。

### 4.3 模式、默认和生效范围

| 项目 | 既定处理 |
|---|---|
| calType 编号 | ZERO=0、DJD=1、CHAR=2、POS=3、ACT=4、MIX=5；Runner 的 2..4 限制仅记录为原调用方限制 |
| acType 编号 | FAST=0、SLOW=1、FAST_BELLHOP=2、FAST_RAM=3、FAST_KRAKEN=4 |
| ACT/MIX | 先接收角色 targetDepth，后发射角色 sonarDepth，两个角色同方位；不反转方向 |
| 其他 calType | 单角色实际使用 targetDepth；仅 acType=FAST 执行求解 |
| 非 FAST 单角色 | 不新增其他求解算法；结果 0 层，保留元数据和原显示阈值 |
| 原显式拒绝 | latitude 不在[-90,90]、longitude>360、sonarDepth<2、frequency<=1e-3、calRange<5km |
| 原数值安全 | 非有限量、除零、越界等未定义/不可安全执行输入单列证据；不自动扩大物理拒绝条件 |
| modelCode | 完整块内缺省14；原该路径不参与模型选择，不能新增调度含义 |
| AcousticParamsData 必要路径缺失 | 整组缺省，不能逐字段填补出另一组参数 |
| 整组缺省 | modelCode999、dB/lambda、Thorp、vacuum、halfspace、-89、89、0、301、Incoherent、B |
| 有效开角 | 保留 anglesStart+0.1、anglesEnd-0.1 及原 float 量化顺序 |
| acoustics 缺少必要路径 | dataOrigionType=-1，保持原初值和处理顺序 |
| arraymode/arrayangle | 默认0/0；仅模式1/2启用5/18元阵，不采信原错误注释 |
| 阵列 | 间距2.54，中心为该角色源深度，Uniform、normalizePower=true、phaseSign=-1，强制Coherent |
| dataOrigionType=7 | 解析 ObsDataParam 的 l、beta、lengthObs、cObs、zObs |
| 观测修正 | ACT/MIX应用，单角色不应用；l 实际×1000；公式、H=200和平滑窗口5保留 |

默认和服务分支集中在插件 AcousticInput/AcousticCase，不新增 ScjsInput 类或 Scjs 运行模式。
原命令行只用于验证参考，不成为正式北向入口。

## 5. 环境与物理输入等价性

### 5.1 数据文件与资源部署

准备实例配置原始地形、区域/全球声速和底质资源家族；求解实例仅启用 solve_section，
不要求环境清单。服务接受原路径选择，部署配置可以将原部署路径映射到可访问的同源文件，
但不能要求调用方提供新的标识、布局或材料。未映射路径按已支持来源规则处理，
不可根据另外一个变量“能读取”而自动改变原数据来源。

全球声速 sp_array(depth,lat,lon)，区域声速 SVEL(DEPTH,LAT,LON)，地形 elevation，
底质变量 SSS、ALPHA、SD。字段布局、存储类型、坐标顺序和原始数值逐项对照。
通用 CF 解包及其他环境布局仍可保留，但不是声学等价的默认处理。
读取约定按实际格式、数值编码和数学采样规则命名，不设程序名兼容模式。

| 事项 | 必须落实的行为 |
|---|---|
| 完整采样 | 按旧跨度/坐标数量、正北端点纬差确定点数，各方向同点数；比较完整距离、位置、索引和矩阵 |
| 查询范围 | 保留 CalRange+1km 查询/箱体范围、各数据自身步长、接收端点Linspace |
| SSP 末点 | 保留原末端外推和梯度，不自动追加覆盖点，不用覆盖检查改变输入 |
| 区域越界 | 任一采样索引越界，重新用全球月度声速查询整个断面，沿用原已调整距离，不只补越界列 |
| FIO 缺测 | 首个负值或NaN后的旧填补路径保留 |
| 全球来源缺测 | 原读取截断以NaN为条件，不能与FIO负值规则合并 |
| 顶部缺测 | 原补1500路径保留，不新增顶部缺测拒绝 |
| 材料选取 | SSS月度文件、ALPHA原频率集合最近文件、SD原固定文件，按地形采样索引读取 |
| 材料初始缓冲 | 1600/0.80/1.80 |
| 装配时NaN替代 | 1600/0.5/1.8；不得与初始0.80合并 |
| 横波 | 原目标路径速度及衰减为0 |
| 衰减 | dB/m/kHz、Params_Lose、dB/m、Nepers/m、Quality_Factor、dB/lambda × 无附加/Thorp/Franc_Garr |
| 密度与速度 | 密度g/cm³、速度m/s，不默改kg/m³；保留材料衰减原单位解释 |
| 半空间 | 深度取SSP最大深度，材料取首个地形采样材料，实际底界仍沿地形 |

缓存只保存有界元数据；同次重复列读取和稳定数据缓存可保留，
前提是值、类型转换和数值顺序等价。缓存身份包含实际布局及读取约定，
来源覆盖区域、回退和三份材料文件。读取前后、角色派发、异步结果消费及最终交付
复核本次已访问的来源身份；文件变化为运行失败，不作为新的业务参数限制。

### 5.2 数值及特殊分支

复用现有来源明确的数值代码，只替换内存/所有权、控制和接口适配。
不因新目录、对象或协议重排公式、累积顺序、float阶段、插值参数和统计顺序。

- 原起点声速仍NaN、声源在陆地或深于起点水深时，原角色整组各方位70层160 dB、显示阈值160。
  起点判定取原第一方向起点，不改为每方向沿程最浅水深。
- 保留 float 压力幅值平方、Gaussian sigma1、float开方与TL转换。
  非有限幅度替换1e-6得到120 dB；有限零/极小幅度下限1e-8得到160 dB。
- 半空间、海面/海底边界、波束、插值、衰减和阵列覆盖原可接受路径；
  不能用当前“支持矩阵”新增拒绝原可定义计算的组合。
- 某角色无法传播时仍返回对应填充数据；DCP取消、超时、资源和通信失败不进入该分支。
- 实际坐标和默认箱体、原点外推列等均纳入物理输入对照。
  填充格是声明的索引网格，不把它描述成实际传播求解；SDK文件数据按原行索引消费。
- 明确证明的原越界/未初始化修复按独立清单登记原因、影响和独立性质测试。
  既定PCHIP/样条安全修复可保留；新增零经度、极区、缺测或采样改变不自动视作授权bug修复。

## 6. 工况结果组织与裁剪

1. 同一角色按其方位地形最大深度确定原网格，
   正常层数为 floor(maxDepth/depthResolution)+1，实际轴使用原端点均分规则。
2. ACT/MIX保留RX先、TX后。最终DepVec依据后执行TX的各方位层数，
   不能把TX/RX所有角色一起取最少层数。
3. 原外层缓冲先填160，仅复制实际解出的行。RX只有70层而TX有101层时，
   RX尾部保持160再逐索引平均；TX只有70层时按其层数交付。
4. 双角色逐点 (TLrx+TLtx)/2，不改强度平均，不反转方位；平均按索引并沿用原目标网格，
   不增加重采样。
5. 每工况按最终各方位公共最少层数裁剪。1000m/800m示例交付81层，
   不扩展到101层、不补800m以下的完整新行。实际深度轴保留各方向原前缀。
6. 原 get_minBZ_int 首项0的行为保留，不自行改成忽略0取正数最小值。
7. 不新增地形下掩膜。原矩形网格求解和平滑值保留，仅旧未计算缓冲使用160。
8. 原角色显示统计在完整角色矩阵上计算；沿用原中值、样本标准差、取整、
   50/60偏置及声线数分支的执行顺序。双角色显示阈值算术平均，
   不由裁剪后矩阵重新计算、不把ResTLMinVal当真实最小值。
9. 交付真实minimum对应交付矩阵；SourceSummary.original_statistics及original_grid
   保留裁剪前角色信息，不再传输两份完整角色矩阵。
10. 非FAST单角色：0层，无层文件；MinVal初始化首方位160、其余0。
    outcome明确为NOT_CALCULATED，有序方向及显示阈值仍存在，field.data和minimum缺失。
    不补SLOW算法，也不在本轮静默修复原初始化行为。

## 7. SDK 与旧文件交付

### 7.1 SDK公开行为

交付 C++17 头文件、`libdcp_acoustic_sdk.so`、CMake导入目标、依赖和安装消费者示例。
对外只使用标准库及必要值类型，使用兼容编译器和标准库ABI，不暴露protobuf生成类型、
HTTP实现、NetCDF、Eigen或DCP宿主类型。实现通过PImpl封装。

公开能力：
`Submit(plan,taskJson)`、任务对象的`Wait/Cancel/GetResult`、
`ExportFiles(result,resultPrefix,options)`及同步便利入口`CalculateAndExport`。
可失败操作使用明确的成功/失败值，携带提交、执行、下载或导出阶段。
全流程成功只有在全部文件可消费时返回；导出失败仍可重用已完成Job/下载结果重新导出。

只访问Platform公开HTTP，尊重status_url/result_url。收到HTTP200状态体只代表查询成功，
由state判定计算成功。Wait本地期限届满不表示远端停止，Cancel调用正式根树取消入口；
任务析构不隐式重发或取消远端任务。允许Cancel与Wait并发，网络操作和回调不持状态锁。
提交响应不确定时不自动再次POST；查询和下载重试只能针对原Job并受其保留期/本地期限约束。

下载核对返回编码、长度、根关联和实际发布，截断、未知版本、过期和错误字段明确失败；
byte/frame/数组额度在分配前检查。接收缓冲、解码矩阵和导出暂存按真实同时存活份数计费。
不在SDK读环境、拆任务、做声学合成或裁剪。

### 7.2 旧文件合同

前缀由调用方提供，使用与原消费者相同的resultPrefix语义。
旧固定/root任务目录仅是参考定位，不复制到生产实现。

~~~text
<resultPrefix>_ResAllDepth_<lon>_<lat>_<depth>_<freq>.bin
<resultPrefix>_ResTLMinVal_<lon>_<lat>_<depth>_<freq>.bin
<resultPrefix>_ResTLAllDep_<lon>_<lat>_<depth>_<freq>_<layerIndex*10>.bin
~~~

lon/lat/depth/freq均沿用std::to_string格式；ACT/MIX depth=sonarDepth，
其他分支depth=targetDepth。后缀固定layerIndex*10，不改用实际轴或depthResolution。
原文件不存坐标轴，SDK额外结果类型保留实际轴但不改变文件布局。

| 文件 | 头后内容 |
|---|---|
| 公共8字节头 | ASCII SCJS(4) + uint16版本1 + uint8类型 + uint8保留0 |
| ResAllDepth，类型1 | int32层数 |
| ResTLMinVal，类型2 | int32方位数 + double[方位] |
| ResTLAllDep，类型3 | int32方位数 + int32距离数 + double[方位][距离] |

字节序保持原机器序；目标x86_64/aarch64消费验证，不改成新的文件版本。
单个层文件按方向主序写，避免额外分配整份多工况矩阵。
TXT选项保留原默认流精度、阈值空格分隔、层值逗号分隔及每行末尾逗号。

### 7.3 同名工况与交付原子边界

对旧文件主干冲突的工况，全部使用
`<parent(resultPrefix)>/cases/<caseIndex>/<basename(resultPrefix)>`作为独立前缀；
保持内部旧文件名。无冲突工况使用调用方原前缀。
即使当前内容相同也保留各工况关联，不以近似数值相等合并工况。

返回有序 `CaseFiles{caseIndex,resultPrefix,files}`，验证消费者据此消费。
普通CAS输入保持原单前缀消费；冲突场景须正式消费者接入映射，不能声称原单前缀可保留全部结果。

本次导出先在自己的暂存目录生成完整集合并检查长度/数量，再发布文件，
以SDK成功返回和完成清单为可消费时点。不宣称多文件rename天然原子；
发布中失败返回导出错误，报告已发布/暂存清单供重导出，不宣称成功、不清理无关文件。
原有同前缀目标文件允许按本次导出覆盖，其他文件不碰。

## 8. 单文件声学 protobuf v2

附录A是唯一完整schema。它只定义声学业务载荷，不定义service/RPC，不携带端点、授权、
线程许可、deadline或取消命令。载荷仍由正式Publish/Fetch/Report及Workflow链交付。

| 操作 | 输入 | 成功输出 |
|---|---|---|
| calculate，Workflow/Public | plan+task JSON | AcousticPayload.calculation_result |
| solve_section，Compute/Internal | AcousticPayload.section_task | AcousticPayload.section_result |

版本由AcousticPayload.version=2明确声明，属于opaque业务正文版本，不复制公共RPC版本。
oneof仅有一个正文；错误使用公共执行错误而非声学error成功正文。
case/方向索引从0开始，使用optional检查显式存在；原calType/acType数字不重新编号。
其他typed枚举在C++/PB间逐项转换，UNSPECIFIED不当默认物理模型。

公共对象聚合：
`Material{compressional:WaveProperties,shear:WaveProperties,density}`，
`WaveProperties{speed,attenuation}`；衰减解释归`AttenuationSettings{unit,model}`。
阵列传实际element_depths，长度表达数量，不再同时发送count/spacing或复权重。
声场只定义`SoundField{Grid,loss}`，内部和完整结果复用。
角色原统计/网格保存摘要，完整结果不再次包含两份原TX/RX矩阵。

解码在protobuf及最终数组分配前核对真实消息大小、重复字段累计额度和乘法溢出；
检查必要子对象、工作键、枚举、形状、实际轴、源配置和准备记录。
重复/错误oneof正文和错误消息种类拒绝；未来未知附加字段可按同版本兼容规则跳过。
成功SoundField损失值有限；准备中的旧缺测标记与合法无传播分支按物理规则处理，
不能用全层“所有输入必须有限”检查提前改变已确认分支。

ExecutionRecord是从实际公共回执生成的只读值，不可用于路由或证明退出，
不伪造当前作者接口无法取得的子taskId。根ID使用正式RootTaskId，叶由SectionKey关联。

## 9. 配置、资源与错误策略

- prepare实例启用calculate并登记原始数据家族及可访问路径；solver实例启用solve_section；
  两者可在同一程序实例中启用，仍由DCP统一管理。新增SDK不启动任何服务。
- 当前部署默认参考：窗口4，根输入峰值64MiB，根结果峰值256MiB，
  根JSON16MiB、叶输入64MiB/结果32MiB。S0核对最新公共基线允许值，取各限制较小者。
- 这些是部署容量，不是物理参数限制。协议字节、环境数组、角色结果、合成、
  编码/解码、传输尾部和求解工作区分别计费；峰值按真实同时存活对象估算后复核capacity。
- 保留DCP树深/数量准入，不把原合法多工况误报参数非法；不通过拆成多个北向Job规避完整性。
  规模超过真实支持容量时返回资源失败及可诊断的阶段，不悄悄丢工况。
- 准备读取失败、DatasetChanged、codec失败、物理输入错误和资源不足在插件边界映射；
  取消/期限保留公共稳定码及执行事实。根成功仅在所有case完成、数据身份复核和最终编码成功之后。
- 不在算法或完成回调中调用等待自身排空的Stop；程序通过框架完成启动、停止和失败回滚。

## 10. 分阶段实施与产物

每阶段交付完整可验证行为，同步调用方、必要测试和说明。现状均为待实施，
本轮保存方案及proto语法检查不标记业务阶段完成。

| 阶段 | 依赖 | 实施内容与明确完成门槛 |
|---|---|---|
| S0 基线和参考 | 公共v10计划验收 | 冻结实际提交/源摘要/编译器、保护工作区；登记数据和原全部中间值；非空现行测试通过或说明原阻断 |
| S1 模块边界 | S0 | include/src公开边界、两核心目标、任务状态迁插件；公开头独立消费者和既有数值回归通过 |
| S2 环境对齐 | S1 | 原格式、完整采样、回退、两类缺测、三材料及身份；原读取接口逐值对照通过 |
| S3 物理准备/求解 | S2 | 完整参数和6×3衰减、阵列/观测/半空间及特殊分支；物理输入相同、冻结数值/线程矩阵通过 |
| S4 单文件协议与服务 | S3 | Appendix schema、字段转换、单/多工况、关联/预算/期限/完整合成；两节点、乱序和错误/取消场景通过 |
| S5 SDK和文件 | S4 | CPP17动态库、HTTP、下载/重导出、BIN/TXT、冲突目录；独立安装消费者及原读取实现消费通过 |
| S6 打包与交付验收 | S5 | 发布身份、SDK及私有依赖清单、三拓扑、两模式、依赖门禁和文档收口；所有本范围门槛有真实新证据 |

S0在隔离测试目录构建完整原参考驱动，允许替换任务获取、数据根和输出位置，
不替换解析、物理处理、合成和文件格式。登记参考源与仅为执行适配的变换清单，
Global源只读。数据不足时，构建实际格式、类型、维度和非恒定属性梯度的NC夹具，
同时通过原读取接口消费；合成数据只证明所覆盖流程，不宣称代表全部生产海洋场景。

S1搬移现有科学源码保持表达式与结合顺序，先证明结构重组不改变数值；
然后S2/S3按本计划对齐当前差异。Byte v1和科学夹具保留作为测试归档，不重新录制覆盖。
同一旧内部入口退出时同步移除生产目标和消费者，不长期并存第二套声学业务实现。

## 11. 验收矩阵与执行命令

| 层级 | 必测场景 / 验收 |
|---|---|
| 请求 | 原完整/缺路径/数字字符串/无关字段；源角色映射；CLI六位小数；原明确拒绝及未计算分支 |
| 文件 | 原sp_array/SVEL/elevation/SSS/ALPHA/SD布局与类型；真实文件及同格式梯度夹具；generic CF能力不被删除 |
| 采样 | 全点数、位置、轴、索引和矩阵；末点短覆盖；区域部分/全部越界全断面回退；不同月与最近频率 |
| 准备 | 两种来源缺测、顶部/尾部；材料0.80/0.5不同阶段；原点外推、箱体、半空间、观测生效范围及l×1000 |
| 数值 | 六衰减单位×三模型，边界/波束/场模式；5/18阵；70层160和非有限120/零值160；原float和平滑顺序 |
| 合成 | 单源、ACT/MIX；RX70/TX101、RX101/TX70；1000m/800m；首项0；地形下值；裁剪前显示统计及裁剪后minimum |
| 协议 | 三body类型、版本、首索引0、缺必需值、非法枚举、数组溢出/超限/截断、double往返和字段错配 |
| 分布式 | 单工况多节点、多工况、重复方位、乱序、重复、错误关联/实例/发布；首错、预算、文件变化、父取消、逐工况期限及真实排空 |
| SDK | Submit/Wait/Cancel/GetResult/导出，同步便利入口，Wait与Cancel并发，提交不确定不重发，下载截断/过期/导出失败和重导出 |
| 文件消费 | 原BIN读取函数的头/长度/矩阵及TXT；原命名、深度后缀、0层；冲突目录和逐工况前缀；原CAS样例只读驱动 |
| 依赖安装 | 公开头独立编译；SDK无core/environment/framework动态依赖；计算无PB/JSON依赖；安装外部CPP17消费者 |
| 平台 | combined/control+execution三正式拓扑；最终x86_64/aarch64按实际可用平台标记覆盖或未覆盖 |

物理输入、选取来源、标量、采样轴/矩阵和材料先逐项对齐；
不得用TL容差抵消输入变化。冻结18组已有夹具，1/2/4/8线程，
正常TL最大绝对误差默认<=0.01dB；坐标、元数据、显示阈值及既定填充值按对应精确合同验证。
超过门限时定位根因，不自动放宽。经批准的未定义行为修复用独立数学/安全性质验收并保留差异说明。

测试放置：test/modules/environment、test/modules/acoustic、test/plugins/acoustic、
test/sdk/acoustic。SDK相关目标使用module:acoustic标签，接入现有acoustic suite，
不为此增加另一套测试入口。测试命名符合DCP规范。

实施时使用以下正式入口，先确认选择非空；这里记录计划命令，不代表已经运行：
~~~bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --list --suite environment --suite acoustic --suite plugin_framework
./scripts/run_tests.sh debug --suite environment --suite acoustic --suite plugin_framework -- --parallel 3
./scripts/build.sh release
./scripts/run_tests.sh release --list --suite environment --suite acoustic --suite plugin_framework
./scripts/run_tests.sh release --suite environment --suite acoustic --suite plugin_framework -- --parallel 3
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
./scripts/run_tests.sh debug --list --regex 'acoustic.*(sdk|install)|component_packages|package_install'
./scripts/run_tests.sh debug --regex 'acoustic.*(sdk|install)|component_packages|package_install' -- --parallel 1
~~~

S6接口/协议/作者层影响范围再选择实际消费者测试，完整验收使用run_tests.sh两模式全量。
LLVM18格式/必要tidy检查本轮手写文件和公开头消费者；数值/所有权改动执行必要ASan/UBSan，
不默认新增TSan或扩大所有配置。记录命令、工具、选中的真实目标数、退出码、失败和复验，
已通过且未受后续修改影响的检查不重复。

## 12. 迁移、交付和证据状态

新发布替换旧声学北向形状和业务v1入口，不在新程序维护第二个旧接口。
回滚使用完整旧发布及其独立配置/身份，禁止同一个根任务混用版本或降级到另一科学实现。
共用现行HTTP v4和已经验收的公共RPC v10，不恢复旧通用协议转换层。
修订AGENTS.md中声学protobuf版本、模块地图和现行architecture/reference/acoustic-sdk，
历史计划仅追加新入口链接，不改写原历史验证事实。

安装组件增加acoustic_sdk，包含include、libdcp_acoustic_sdk.so、CMake导入配置、
必要私有protobuf运行依赖和示例；安装RPATH使用自己的库目录。
插件和SDK共用一次生成的proto，独立消费者不需要仓库源树或Eigen/NetCDF/brpc头。
原静态身份数据、data/、用户配置及外部Model包不清理。
正式CAS改造不在范围；对冲突工况消费前缀映射的要求写进示例与交付说明。

当前证据：本轮已经只读核对当前CMake/作者接口、原参数/物理/文件实现，
并通过本地protobuf3.21.12对候选proto进行语法检查（stdin输入、/dev/null输出）。
尚未实施核心改动，未新跑数值、读取、分布式或安装验收；历史局部探针和旧测试不能代替本计划门槛。
后续S0—S6进度和真实验证记录续写本文及verification，不通过问题清单关闭或文档存在宣称行为完成。

## 附录 A：唯一声学业务 proto 正文

本附件固定协议对象、字段编号及单位。字段名不加单位后缀，Proto采用snake_case；
JSON及C++采用小驼峰。原程序名不进入生产模式或对象命名。
以下内容以独立协议目标生成，声学数值核心不依赖protobuf。

~~~proto
syntax = "proto3";
package dcp.acoustic.v2;

// 声学业务载荷；调用、授权、状态和真实退出由 Platform v9 管理。
message AcousticPayload {
  uint32 version = 1; // 固定为 2。
  oneof content {
    SectionTask section_task = 10;
    SectionResult section_result = 11;
    CalculationResult calculation_result = 12;
  }
}

enum SourceRole {
  SOURCE_ROLE_UNSPECIFIED = 0;
  SOURCE_ROLE_SINGLE = 1;
  SOURCE_ROLE_TRANSMIT = 2;
  SOURCE_ROLE_RECEIVE = 3;
}

enum FieldMode {
  FIELD_MODE_UNSPECIFIED = 0;
  FIELD_MODE_INCOHERENT = 1;
  FIELD_MODE_COHERENT = 2;
  FIELD_MODE_SEMI_COHERENT = 3;
}

enum BeamType {
  BEAM_TYPE_UNSPECIFIED = 0;
  BEAM_TYPE_GEOMETRIC_CARTESIAN = 1;
  BEAM_TYPE_GEOMETRIC_RAY_CENTERED = 2;
  BEAM_TYPE_GAUSSIAN_CARTESIAN = 3;
  BEAM_TYPE_GAUSSIAN_RAY_CENTERED = 4;
  BEAM_TYPE_GAUSSIAN_SIMPLE = 5;
  BEAM_TYPE_CERVENY_CARTESIAN = 6;
  BEAM_TYPE_CERVENY_RAY_CENTERED = 7;
}

enum BeamWidth {
  BEAM_WIDTH_UNSPECIFIED = 0;
  BEAM_WIDTH_MINIMUM = 1;
  BEAM_WIDTH_SPACE_FILLING = 2;
  BEAM_WIDTH_WKB = 3;
  BEAM_WIDTH_CERVENY = 4;
  BEAM_WIDTH_NONE = 5;
}

enum BeamCurvature {
  BEAM_CURVATURE_UNSPECIFIED = 0;
  BEAM_CURVATURE_SINGLE = 1;
  BEAM_CURVATURE_DOUBLE = 2;
  BEAM_CURVATURE_ZERO = 3;
}

enum SoundSpeedInterpolation {
  SOUND_SPEED_INTERPOLATION_UNSPECIFIED = 0;
  SOUND_SPEED_INTERPOLATION_LINEAR = 1;
  SOUND_SPEED_INTERPOLATION_N2_LINEAR = 2;
  SOUND_SPEED_INTERPOLATION_PCHIP = 3;
  SOUND_SPEED_INTERPOLATION_CUBIC = 4;
  SOUND_SPEED_INTERPOLATION_QUADRATIC = 5;
}

enum SurfaceType {
  SURFACE_TYPE_UNSPECIFIED = 0;
  SURFACE_TYPE_VACUUM = 1;
  SURFACE_TYPE_RIGID = 2;
}

enum BottomType {
  BOTTOM_TYPE_UNSPECIFIED = 0;
  BOTTOM_TYPE_HALF_SPACE = 1;
  BOTTOM_TYPE_VACUUM = 2;
  BOTTOM_TYPE_RIGID = 3;
}

enum AttenuationUnit {
  ATTENUATION_UNIT_UNSPECIFIED = 0;
  ATTENUATION_UNIT_DB_PER_WAVELENGTH = 1;
  ATTENUATION_UNIT_NEPERS_PER_LENGTH = 2;     // Nepers/m
  ATTENUATION_UNIT_DB_PER_LENGTH_FREQUENCY = 3; // dB/m/kHz
  ATTENUATION_UNIT_DB_PER_LENGTH = 4;         // dB/m
  ATTENUATION_UNIT_QUALITY_FACTOR = 5;
  ATTENUATION_UNIT_PARAMETERS_LOSS = 6;       // Params_Lose
}

enum AbsorptionModel {
  ABSORPTION_MODEL_UNSPECIFIED = 0;
  ABSORPTION_MODEL_NONE = 1;
  ABSORPTION_MODEL_THORP = 2;
  ABSORPTION_MODEL_FRANCOIS_GARRISON = 3;
}

// 表达是否产生声场，不表达 Job 的执行状态。
enum CaseOutcome {
  CASE_OUTCOME_UNSPECIFIED = 0;
  CASE_OUTCOME_CALCULATED = 1;
  CASE_OUTCOME_NOT_CALCULATED = 2;
}

message SectionKey {
  optional uint64 case_index = 1;      // 从 0 开始，必须明确设置。
  optional uint64 direction_index = 2; // 从 0 开始，保留重复方位的独立身份。
  SourceRole role = 3;
}

// WGS84，经纬度为度。
message Position {
  optional double longitude = 1;
  optional double latitude = 2;
}

// 长度和深度为米；网格仍按原端点及点数规则生成。
message AxisSpecification {
  double start = 1;
  double end = 2;
  uint64 count = 3;
}

message GridSpecification {
  AxisSpecification range = 1;
  AxisSpecification depth = 2;
}

// 实际坐标轴，单位为米；不由声明的分辨率重建。
message Grid {
  repeated double ranges = 1 [packed = true];
  repeated double depths = 2 [packed = true];
}

// speed 为 m/s；按深度主序排列。
// ranges 为空表示距离无关，此时 speed.size == depths.size。
message SoundSpeedField {
  Grid grid = 1;
  repeated double speed = 2 [packed = true];
}

// range、水深为米；range 为空且只有一个 depth 表示常量水深。
message BathymetryProfile {
  repeated double ranges = 1 [packed = true];
  repeated double depths = 2 [packed = true];
}

// speed 为 m/s；attenuation 的解释由 AttenuationSettings.unit 决定。
message WaveProperties {
  double speed = 1;
  double attenuation = 2;
}

// density 为 g/cm³；零剪切速度表示无剪切传播。
message Material {
  WaveProperties compressional = 1;
  WaveProperties shear = 2;
  double density = 3;
}

// ranges 为米；为空且只有一个 material 表示常量底质。
message BottomProfile {
  repeated double ranges = 1 [packed = true];
  repeated Material materials = 2;
}

// 衰减单位及吸收模型同时用于水体和底质计算。
message AttenuationSettings {
  AttenuationUnit unit = 1;
  AbsorptionModel model = 2;
}

// half_space_depth 在 HALF_SPACE 分支生效；材料取 Medium.bottom.materials[0]。
message BoundarySettings {
  SurfaceType surface = 1;
  BottomType bottom = 2;
  double half_space_depth = 3; // 米；当前准备规则取声速场最大深度。
}

message Medium {
  SoundSpeedField sound_speed = 1;
  BathymetryProfile bathymetry = 2;
  BottomProfile bottom = 3;
  AttenuationSettings attenuation = 4;
  BoundarySettings boundaries = 5;
}

// 传输实际阵元深度，长度表达阵元数量；不再同时传 count/spacing。
// 深度为米，指向角为度；当前阵列采用 Uniform 窗。
message VerticalArray {
  repeated double element_depths = 1 [packed = true];
  double steering_angle = 2;
  bool normalize_power = 3;
  sint32 phase_sign = 4;
}

// 频率为 Hz，深度为米；没有 array 表示单点声源。
message Source {
  double frequency = 1;
  double depth = 2;
  VerticalArray array = 3;
}

message BeamSettings {
  BeamType type = 1;
  BeamWidth width = 2;
  BeamCurvature curvature = 3;
  bool shift = 4;
}

// 角度为度；step 为米，0 保留自动步长含义。
message RaySettings {
  uint64 count = 1;
  double start_angle = 2;
  double end_angle = 3;
  double step = 4;
}

message PropagationBox {
  double range = 1; // 米
  double depth = 2; // 米
}

message SolverSettings {
  FieldMode field_mode = 1;
  BeamSettings beam = 2;
  RaySettings rays = 3;
  PropagationBox box = 4;
  SoundSpeedInterpolation interpolation = 5;
}

message SourceRecord {
  string dataset_id = 1;
  string quantity = 2;
  string fingerprint = 3;
  uint64 time_index = 4;
  bool observations_applied = 5;
}

message PreparationRecord {
  repeated SourceRecord sources = 1;
  string rule = 2;
  repeated string warnings = 3;
}

// 完整的已准备物理输入；不含路径、JSON、线程或期限。
message SectionInput {
  Source source = 1;
  Medium medium = 2;
  GridSpecification receiver = 3;
  SolverSettings solver = 4;
}

message SectionTask {
  SectionKey key = 1;
  SectionInput input = 2;
  PreparationRecord preparation = 3;
}

// 唯一声场矩阵定义；loss 为 dB。
// loss[depthIndex * grid.ranges.size + rangeIndex]，所有值使用 double。
message SoundField {
  Grid grid = 1;
  repeated double loss = 2 [packed = true];
}

// minimum 对应当前所附矩阵；无矩阵时缺失。
// display_threshold 保留显示阈值语义，来自裁剪前角色场，不等于真实最小值。
message FieldStatistics {
  optional double minimum = 1;
  optional double display_threshold = 2;
}

message FieldResult {
  SoundField data = 1;
  FieldStatistics statistics = 2;
}

// 只返回成功业务数据；失败通过 Platform 的公共执行结果表达。
message SectionResult {
  SectionKey key = 1;
  Source source = 2;
  SolverSettings effective_solver = 3;
  FieldResult field = 4;
  PreparationRecord preparation = 5;
}

// 保留裁剪前角色摘要，不重复传输原始角色矩阵。
message SourceSummary {
  SourceRole role = 1;
  Source source = 2;
  SolverSettings effective_solver = 3;
  GridSpecification original_grid = 4;
  FieldStatistics original_statistics = 5;
}

message DirectionResult {
  optional uint64 index = 1;
  double direction = 2; // 度，保留原值与原顺序。
  FieldResult field = 3;
  repeated SourceSummary sources = 4;
  PreparationRecord preparation = 5;
}

// 有效工况参数回显；频率为 Hz，深度为米。
// cal_type/ac_type 保留原编号，不用新枚举重新编号。
message CaseParameters {
  Position position = 1;
  double frequency = 2;
  double sonar_depth = 3;
  double target_depth = 4;
  optional int32 cal_type = 5;
  optional int32 ac_type = 6;
}

message CaseResult {
  optional uint64 index = 1;
  CaseParameters parameters = 2;
  CaseOutcome outcome = 3;
  repeated DirectionResult directions = 4;
}

message Implementation {
  string plugin_id = 1;
  string version = 2;
  string package_digest = 3;
}

// 实际执行回执的只读记录，不承担路由、授权或生命周期控制。
message ExecutionRecord {
  SectionKey key = 1;
  Implementation implementation = 2;
  string operation = 3;
  string plugin_instance_id = 4;
}

message CalculationResult {
  string calculation_id = 1;
  repeated CaseResult cases = 2;
  repeated ExecutionRecord executions = 3;
}
~~~
