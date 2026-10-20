# Platform 与 Plugins 架构重整实施方案

> 状态：插件实体与发布模型整改已实施并完成验证，当前架构见本轮章节。此前整体重审 R0—R6 已完成，其记录与图中未更新的插件局部仅作前轮对照；本轮实体、配置和资源所有权约定覆盖旧 R4。历史计划不作为本轮完成证据。

## 插件实体与发布模型整改（本轮执行）

状态：P0—P4 已完成。起点为提交 afd38b72，启动时工作区干净。下方 R0—R6 是前轮完成记录，不作为本轮新模型的完成证据。

目标：让一个具体 Plugin 对象拥有发布属性、Compute/Workflow 行为和作者资源；唯一有效实例配置驱动内部机制，广告仅作登记投影。
非目标：不调整 Global 数值算法，不新增操作注册框架或运行时依赖，不部署或发布；提交仅按用户明确指令执行。
兼容边界：HTTP v4、RPC v12、数据库 Schema 10、Model ABI、BTL1 和现有 CLI/YAML 保持。
v12 definition.operations 是完整发布合同，definition.limits 是发布上限，enabled_operations 是实际启用和 IO 限额，
max_running/max_live_sessions 是实际实例容量；远端不据缺失字段推算实际队列配置。同版本允许不同资源 profile。

| 阶段 | 范围、依赖和完整行为 | 风险与验收 |
|---|---|---|
| P0 | 固定接口、所有权和基线；续写本计划 | 保留已有工作；本轮证据独立保存 |
| P1 | contracts、codec、Platform 和目录消费者：合同/发布上限/启用项分离 | 完整合同一致性、同版多 profile、启用子集、容量筛选、v12 字段原义 |
| P2 | framework 作者实体、有效配置、Runtime 和 Generation | 同控制块持有能力；共享活动槽；部分初始化失败与固定停止期限；失败保留整代 |
| P3 | FastAcousticPlugin、ModelPlugin、混合系统插件及消费者 | 资源由实体直接拥有；删除 LoadedPlugin/独立 Executor 拼装和资源闭包；动态库保活到真实返回 |
| P4 | 目标职责、依赖守卫、现行文档和统一验证 | Debug/Release 消费者及全量；相关 ASan/UBSan；LLVM 18 格式/分析；真实依赖闭包 |

P1 与 P2/P3 按冻结的公共类型并行实施；P2/P3 共享作者接口，P4 统一编译验收。
公开 C++ 接口有意迁移，不保留旧 DTO 别名。PluginContract 仅含 release 和完整 operations；
PluginPublishedLimits 约束允许配置达到的五项上限；EnabledOperation 携带完整操作和实际 IO；
PluginExecutionConfig 唯一保存有效预算与启用项；PluginAdvertisement 由这些事实投影。
maxActiveExecutions 约束 Compute 与 Workflow 共用的业务活动，等待子调用的 Workflow 仍占 live session，按既有规则让出并重取活动槽。
排队数为零时排队字节字段不参与准入，不强制归零。

Generation 先持有完整 Plugin，再初始化资源；构造不启动后台工作。内部机制通过同一共享控制块持有相应能力，
不得用裸借用替换原有超时保活。请求/执行/报告排空后再排空 Plugin 资源，所有阶段共用首次停止的绝对期限。
未排空保留整代且拒绝重启；干净重启重新创建完整 Plugin。Runtime 不再维护作者排空闭包。

证据目录：build/verification/plugin-object-redesign-20261020。实际命令、初次失败、修正与未覆盖边界见 docs/verification.md 本轮记录。
本轮实现与验证没有部署或发布；Git 提交由用户另行授权。

### 本轮完成与整体复核

- P1：删除旧四类核心 DTO，完整发布合同不含展示/容量；Platform 路由直接使用完整启用行，
  目录展示使用 AvailablePluginPublication，保持原操作顺序与同版本资源 profile。
- P2：新增实体与作者有效配置，Runtime 不再消费登记广告作为配置。
  Generation 先拥有实体再初始化，Compute/Workflow 使用同一控制块，资源清理由实体方法承担。
- P3：FastAcousticPlugin 直接拥有求解池/快照器；ModelPlugin 合并原独立执行器并直接拥有动态库；
  M1 一个实体实现两个行为接口。删除 LoadedPlugin/Loader、作者资源盒和排空闭包。
- P4：同步全部消费者、目标归属、依赖守卫与现行文档。两模式全部 115 个测试目标都有通过证据，
  ASan/UBSan 38 个目标均经全量选择和必要复验覆盖；日志资源时序另重复 20 轮通过。
  101 个手写文件格式、28 个变动生产 cpp 分析及两模式实际依赖检查通过。

| 原问题和代码证据 | 最终改善与抽象影响 | 行为验收 |
|---|---|---|
| 旧 PluginDefinition 把稳定 release/operations 与展示、五项容量混装 | PluginContract 仅保留真正发布合同；上限单独维护，广告仅投影；无兼容别名 | 同版本不同 profile、空展示名、完整合同冲突、v12 字段原义 |
| 旧 capabilities 只含操作名，Runtime 与 Platform 要跨表关联 kind/codec 和 IO | EnabledOperation 是完整有效行；实际预算只有一份 PluginExecutionConfig | 禁用项、编码/种类一致、实际容量、未知操作错误码和发现顺序 |
| LoadedPlugin 返回两个执行器及资源盒/闭包，实体、业务与资源相互分离 | 同一 Plugin 派生对象拥有属性、行为与独占资源；保留两个真实行为接口，不新增应用壳/Factory 类 | Compute/Workflow/混合、正式声学、Model ABI 与真实拓扑 |
| 作者资源在初始化交付与 Runtime 停止之间跨所有者 | Generation 先取得完整实体；内部机制共享保活，停止后由代调用实体资源排空 | 部分初始化 false/throw、超期保活、固定期限、失败保代、新代重建及动态库真实返回 |
| 共享缓存若从父启用 IO 取额度，会误约束独立子结果 | FileStore 使用独立缓存预算，各操作仍在自身边界约束；无新配置或 DTO | 父 1KiB IO、通过真实流接收较大子结果、父最终输出仍受限 |

本轮没有按流程步骤新增转发类，发布合同、实例配置和运行账本各自只有明确维护位置；
业务终态、实际返回、报告 ACK、作者资源和通信关闭保持独立。
剩余事项仅为记录的未覆盖环境与性能范围，不留待迁移的生产接口或未处理的本轮失败。

### 本轮插件架构与目录

```mermaid
flowchart TB
    Main["具体进程 Main<br/>解析输入与每代创建规则"] --> Gen["PluginHostGeneration<br/>先拥有实体，再初始化与装配；固定停止期限"]
    Gen --> Entity["一个具体 Plugin 实体<br/>不可变发布属性 + 业务行为 + 独占作者资源"]
    Gen --> Setup["PreparePluginInstance<br/>发布上限 + 部署输入 → 唯一有效配置"]
    Entity --> Setup
    Setup --> Config["PluginExecutionConfig<br/>完整启用行 + 实际共享预算"]
    Gen --> Runtime["PluginRuntime<br/>统一任务入口、状态与最终提交"]
    Config --> Runtime
    Entity -->|"同一共享控制块持有相应能力"| Compute["Compute 内部机制"]
    Entity -->|"同一共享控制块持有相应能力"| Workflow["Workflow 内部机制"]
    Runtime --> Compute
    Runtime --> Workflow
    Compute --> Activity["共享 RuntimeActivity<br/>Compute 与 Workflow 业务活动槽"]
    Workflow --> Activity
    Entity -.-> Ad["登记投影 PluginAdvertisement"]
    Config -.-> Ad
    Ad -.-> Catalog["Platform 实时目录与路由"]
    Runtime -.->|"算法、请求与报告排空后"| Drain["Generation 调用实体资源排空<br/>完成后释放端点与连接"]
```

图中实线表示使用或持有关系，虚线表示投影或停止阶段；Compute/Workflow 按实际启用项创建。
发布合同不承载生命周期，登记投影不反向控制 Runtime。实体内部直接持有资源，不再设置独立资源包和排空闭包。

```text
src/contracts/
├── PluginContract.h/.cpp          # 发布身份、完整操作合同与纯选择规则
└── PluginRegistration.h/.cpp      # 发布上限、完整启用行、登记投影与校验
src/plugins/framework/
├── api/
│   ├── Plugin.h/.cpp              # 作者实体、属性与资源生命周期接口
│   ├── PluginExecutionConfig.h    # 冻结有效配置，作者无需依赖 Runtime
│   ├── PluginExecutor.h           # Compute 行为
│   ├── WorkflowContext.h/.cpp     # Workflow 行为与调用上下文
│   ├── PluginExecutionContext.h
│   └── ExecutorOutcome.h
├── application/                   # 进程输入、实例配置、整代与端点装配
├── execution/                     # 统一执行、共享准入/活动、独立退出及报告
├── delivery/                      # 入站任务与结果交付协议
├── registration/                  # 登记值传递、租约恢复与 RPC 适配
└── input/                         # 可选 JSON 解析和输入快照窄目标
src/plugins/FastAcoustic/
├── FastAcousticMain.cpp           # 输入及每代实体创建
└── FastAcousticPlugin.h/.cpp       # 发布、声学执行、池及快照资源
src/plugins/model/
├── ModelMain.cpp                  # 包路径、静态身份与每代实体创建
├── ModelPlugin.h/.cpp             # 发布、ABI 执行与动态库所有权
├── ModelPackage.h/.cpp            # 包解析及元数据校验
├── ModelLibrary.h/.cpp            # 动态库 RAII 与 ABI 调用
└── ModelContract.h                # 模型包约定
```


## 整体重审后的实施方案

### 目标、非目标与兼容性

根调用具有唯一编排入口；本地与RPC共用正式发布行为；角色组合只负责明确接线、资源保活和跨角色阶段；插件有效实例配置与任务执行入口单一。
保留Job/Task职责区别、公共合同、输入/结果预算、独立执行事实及原始正文。不提交、部署或发布，不扩展到Global算法或引入新运行时依赖。
HTTP v4、RPC v12、数据库格式、Model ABI、BTL1、原期限和错误语义保持；内部C++接口、调用者、目标职责与现行文档共同迁移。

### 本轮裁决

- 保留Task目录与值/状态/协议隔离、framework/api/delivery及两个可选输入窄目标；目录移动本身不计为整改完成。
- 撤销五个Control包装类型，ControlRuntime直接拥有正式组件并维护内部接线；以实际发布业务建立TaskPublication/ExecutionPublication，不复制整个Runtime接口。
- Node、Task、Job先完整建立，再绑定通知；combined通过具名端口连接，Control不借用完整ExecutionRuntime。
- 根合同选择、接纳、等待、取消竞争和结果领取进入现有JobService。HTTP保留协议映射、断连信号、预算交接与实际发送尾部。
- TaskControlRpc与NodeExecutionRpc只适配线上边界；正式本地发布不调用RPC对象。入站流归适配器，出站流/通道与发布收尾归发布行为。
- Generation保留整代生命周期、固定期限和三角色交错顺序；共享服务的字段路由由专属协议适配器维护。
- 插件根据实际启用操作派生有效配置；Runtime拥有共享状态与作者资源的排空责任，Compute/Workflow作为内部机制；撤销NodeConnection，Endpoint只在完整服务组规则成立时保留。

### 阶段、依赖、风险与验收

| 阶段 | 完整行为与涉及模块 | 依赖 | 风险与最小充分验证 |
|---|---|---|---|
| R0 | 记录已有未提交改动和本轮接口合同 | 无 | 保留现场，不回退无关内容 |
| R1 | JobService完整根调用、HTTP纯适配及预算/租约交接 | 原Task业务接口 | 接纳失败、同步完成、断连与成功竞争、错误映射及HTTP实际尾部 |
| R2 | 控制/执行正式发布入口，本地与RPC共用；Node会话值合同隔离 | 先确定两侧端口 | 一次派发权、准确实例、握手窗口、取消重入、结果ACK与真实流关闭 |
| R3 | 撤销控制包装、完整构造后接线；共享RPC从Generation分离 | R1/R2接口 | 三角色、局部构造失败、部分注册失败、固定停止期限及通知源寿命 |
| R4 | 插件有效配置、内部机制、直接通信所有权与作者资源排空 | 插件配置接口一次确定 | Compute/Workflow/混合/实际启用子集、READY、报告重试、失败保活与动态库 |
| R5 | CMake职责、真实依赖守卫、全部消费者与现行文档 | R1—R4收口 | 新行为不绕过原禁链；本地入口无RPC对象依赖；无纯转发包装 |
| R6 | 最终统一回归与整体设计复核 | R5 | Debug/Release全量、相关ASan/UBSan、LLVM18格式/tidy及完整行为解释 |

各阶段形成可验证行为，但合并验收覆盖整条调用、取消与停止链；不能用某个文件变短或某个局部测试通过关闭整体问题。
初步静态审查发现的Publishing执行事实推导和取消异常边界，只有直接影响本轮完整行为时才纳入实现并增加相应回归；其他观察保留为评审事项。
证据目录为build/verification/architecture-redesign-20261020。前轮architecture-reorganization目录结果仅作基线，不复用为本轮通过证据。

### 本轮执行记录

- R0：以现有未提交工作区为起点，记录HEAD、改动清单及文件摘要；未提交、未重置。
- R1：JobService::InvokeRoot完整根用例及HTTP预算/结果租约交接已落地，新增领域与真实HTTP回归。
- R2：TaskPublication/ExecutionPublication已成为本地与RPC的共同正式入口；Node会话值合同与客户端实现独立。
- R3：撤销五个Control包装；Control直接组合正式组件，通知完整构造后绑定，CombinedTaskRpc独立窄协议目标。
- R4：插件唯一有效配置、实际启用机制、直接通信所有权、完整服务组READY和Runtime作者资源排空已落地。
- R5：中央目标、真实依赖门禁和消费者已同步；40项守卫脚本回归通过，两种构建的实际依赖/头闭包检查通过；现行文档已更新。
- R6：Debug/Release全量各115/115，ASan/UBSan定向35/35通过；109文件格式及diff检查通过。
  全30个变动生产cpp的LLVM18分析已完成，唯一阻断为HTTP成功结果的可选元数据访问。
  HTTP改从已核对的冻结输出编码投影Content-Type，单文件LLVM18复验退出0；
  Debug、Release、ASan/UBSan分别对HTTP、JobRegistry和ExecutionOutcomeFlow复验3/3通过。
  初次失败与修正后证据均保留，没有因这一等价读取调整重复全部验证。

完整架构复核确认：Generation没有接管根业务用例；跨角色不传整个Runtime；共享RPC具有真实协议职责；
通知、一次完成、真实退出、结果ACK与固定停止期限分别保持。
剩余非阻断理解成本是ExecutionRuntime内部少数[this]回调依赖绑定先于启动与成员顺序，现有接口和路径明确满足；
未来触及可窄捕获具体成员，不为此新增类或扩大本轮整改。
提示级命名、复杂度和按值参数建议保留分类，不机械拆分；最终未覆盖范围见docs/verification.md。

## 原问题、实际改法与验收依据

| 本轮起点的问题和代码证据 | 当前维护入口及改善 | 抽象/状态影响 | 行为验收 |
|---|---|---|---|
| HttpGateway把合同准备、接纳、等待、取消及读取串在协议处理内，完整根用例分散 | JobService::InvokeRoot成为一个完整入口；Gateway只映射协议和交接预算/租约 | 在现有服务增加领域请求/结果，没有新增用例包装类 | 二进制正文、领域失败、断连/期限、成功竞争、HTTP预算和发送租约 |
| ControlRuntime的五个能力包装多数转发，内部本地派发仍借整个ExecutionRuntime及RPC对象 | 直接拥有正式组件，跨角色只传完整借用端口 | 撤销五个Runtime和NodeConnection；不为缩短文件增加层次 | control/combined构造、部分失败回滚、真实拓扑 |
| 根派发、子流准备与RPC适配混在装配和RPC类中，本地调用依赖RPC实现 | TaskPublication/ExecutionPublication分别维护正式发布和本跳资源，RPC仅处理入站协议与Relay | 新对象承担一次交付、完成责任、通道/流及取消，不是纯转发 | 根/子、local/remote、握手窗口、ACK、取消异常和准确退出 |
| Generation直接解释protobuf身份字段，两个角色完整类型进入共享路由 | CombinedTaskRpc独立协议目标，只借生成服务接口和准确归属查询 | 不增加业务状态，不链接Platform状态或角色实现 | combined共享服务及错误来源/实例隔离 |
| 节点通知构造时捕获尚未构造的兄弟成员，安全性依赖隐含启动前提 | 全部成员建立后ConfigureNotifications，扫描运行时拒绝重配 | 无通用事件总线或订阅框架 | 回调锁外读取、运行中拒绝改接线、停止后清除 |
| 插件配置把已加载Workflow当成已启用，HostStatus另存派生副本；作者排空由装配外借执行器 | 唯一PluginInstanceConfiguration按实际启用操作派生，Runtime装配内部机制并拥有作者资源排空 | 状态权威不变；快照只读；后台资源由具体执行器与钩子共享拥有 | 禁用Workflow、混合能力、报告阻塞、资源失败重试、Model动态库 |
| NodeControlClient的公共合同牵入NodeSession实现 | Options/Ports归NodeTypes值合同，客户端与会话独立依赖 | 去除不合理链接和间接头依赖 | 会话/客户端消费者、实际头闭包、直接和传递依赖门禁 |

业务完成、Returned/Drained、结果ACK和通信关闭继续由各自权威维护。重构没有将这些不同事实合成新“完成”状态。
保留framework、作者API、可选input窄目标及Job/Task的单向职责依赖；当前设计的完成依据是完整行为与真实依赖，不是目录数量或代码行数。

## 完整架构图的阅读方式

- 部署图说明进程位置和线上通信；职责协作图说明谁使用谁；时序图说明一次请求如何前进及返回；所有权图说明谁负责保活和释放。
- 图中的职责框不等于必须新增一个类、目录或编译目标。完整根调用优先收拢到现有 JobService；Compute/Workflow 是框架内部机制。
- 流程图实线表示请求或操作，虚线表示返回或报告；图上另有说明时以该图图例为准。所有权图的实线仅表示拥有。
- 成功请求的用户可观察结束点为客户端收到完整 HTTP 响应。Node 查询会返回，插件计算会回传结果，Job 终态提交后仍需完成 HTTP 发送。
- 业务终态、结果确认、真实执行退出、通信排空各有权威。它们不合并为一个“完成”，也不共用一个释放证明。
- 本次设计继续以 HTTP v4、RPC v12、Model ABI、BTL1 和现有容量、期限及真实退出合同为约束；具体类、内部接口和目标归属见本轮架构目录及cmake/DcpModules.cmake。

## 图一：部署拓扑与请求返回

control 只拥有控制职责；execution 只拥有本机执行职责；combined 在同一个 Platform 进程中组合二者。算法始终在独立 Plugin Process 执行。一个执行节点可登记多个插件进程，控制节点可管理多个执行节点。

```mermaid
flowchart TB
    subgraph Split["分离部署：control 与 execution 为独立进程"]
        SC["客户端"]
        SControl["Platform control 进程<br/>HTTP / Job / Task / Node / 投影"]
        SExecution["Platform execution 进程<br/>本机执行 / 插件目录 / 节点会话"]
        SPlugin["独立 Plugin Process<br/>Runtime 与具体算法"]
        SC -->|"HTTP v4：提交完整输入"| SControl
        SControl -->|"PublishTask v12：任务与输入"| SExecution
        SExecution -->|"ExecuteTask v12：任务与输入"| SPlugin
        SPlugin -.->|"原调用流：结果与回执"| SExecution
        SExecution -.->|"原调用流：结果中转"| SControl
        SControl -.->|"HTTP v4：完整结果或错误"| SC
    end

    subgraph Combined["combined 部署：控制与执行职责位于同一个 Platform 进程"]
        CC["客户端"]
        CP["Platform combined 进程<br/>正式本地端口连接控制与执行职责"]
        PP["独立 Plugin Process<br/>Runtime 与具体算法"]
        CC -->|"HTTP v4：提交完整输入"| CP
        CP -->|"ExecuteTask v12：任务与输入"| PP
        PP -.->|"原调用流：结果与回执"| CP
        CP -.->|"HTTP v4：完整结果或错误"| CC
    end
```

combined 按实际绑定目标选择本地端口或远端 PublishTask；并非所有任务都固定在本机执行。登记、Claim/Report 和子调用见后续图，不与输入/结果主链混画。

## 图二：业务职责协作

本图表达业务协作，不表示时间先后。双向线表示操作和返回；Node 与插件目录是支撑服务。结果按原链回到 Job，并由 HTTP 返回客户端。

```mermaid
flowchart TB
    C["客户端"]

    subgraph Control["Platform 控制职责"]
        H["HTTP 边界<br/>路由、编码映射、接收与发送预算"]
        J["Job 完整根调用<br/>接纳、排队、等待、取消竞争、结果交付<br/>拥有请求终态与结果发布"]
        T["Task<br/>任务树、父子权限、冻结选择、绑定与退出事实"]
        N["Node<br/>在线发布、实例租约、目录规则与容量预留"]
        D["统一任务发布行为<br/>绑定后交付、取消、通道与通信尾部"]
        J <-->|"根任务接纳、派发及完成通知"| T
        J <-->|"冻结发布合同与结果上限"| N
        T <-->|"目录复核、准确实例与容量预留"| N
        T <-->|"发布操作、结果及传输事实"| D
    end

    subgraph Execution["Platform 执行职责"]
        E["Execution 业务入口<br/>准确绑定、本机准入、一次执行权、投递及报告"]
        PD["PluginDirectory<br/>插件实例、租约与本机预留"]
        E <-->|"实例查询、预留与归还"| PD
    end

    subgraph Plugin["独立 Plugin Process"]
        B["节点协议交付<br/>输入接收、授权交互、结果与报告确认"]
        R["PluginRuntime<br/>完整任务入口、共享准入、唯一最终提交"]
        M["内部 Compute / Workflow<br/>执行算法、等待与恢复、候选结果"]
        B <-->|"准备任务、完整输入、正式结果"| R
        R <-->|"执行请求 / 候选结果"| M
    end

    C <-->|"HTTP 请求 / 完整响应"| H
    H <-->|"移交输入与取消信号 / 结果读取租约或失败"| J
    D <-->|"本地业务端口或远端 PublishTask"| E
    E <-->|"ExecuteTask / Claim / 结果 / 退出报告"| B
```

Task 的业务准备与发布入口不依赖 RPC 服务对象。本地端口和 RPC 解码后的调用进入同一正式行为；所有协议字段解释留在适配边界。图中的“统一任务发布行为”不预设新建 Publisher 或 Manager。

## 图三：一次成功根调用的完整时序

目标设计将根合同准备、接纳、等待、取消竞争与结果领取收拢到根调用服务；HTTP 不再分别编排这些步骤。为控制宽度，图中 Task 同时表示任务协调及其发布协作，Plugin 表示插件协议交付与 Runtime。

```mermaid
sequenceDiagram
    participant C as 客户端
    participant H as HTTP边界
    participant J as 根调用服务 Job
    participant N as Node目录
    participant T as Task与发布
    participant E as 目标Execution
    participant P as Plugin Process

    C->>H: 完整接收原始正文并校验HTTP边界
    H->>J: 调用目标、原始输入、绝对期限及取消信号
    Note over H,J: 接纳准备期间正文仍受HTTP字节预算覆盖
    J->>N: 准备根合同：冻结发布、操作和结果上限
    N-->>J: 冻结选择或明确拒绝
    J->>J: 预留Job元数据与结果空间
    J->>T: 接纳根树：冻结选择、关联和输入长度
    T->>N: 复核可变目录事实
    N-->>T: 接纳依据或拒绝
    T-->>J: 根树已接纳
    J->>J: 有界队列接纳并接管原始输入
    J-->>H: 通知正文已由Job预算接管
    H->>H: 归还HTTP正文字节预留，入口许可继续保留
    J->>T: 尝试派发，暂满时队列继续保有输入
    T->>N: 预留准确节点、插件实例与容量
    N-->>T: 准确目标及拥有型预留
    T->>T: 建立绑定并提交一次派发权
    Note over J,T: 派发提交同时通知Job进入Running<br/>提交失败不发送正文，按原接纳责任回滚

    alt 目标位于同一Platform进程
        T->>E: 通过正式本地业务端口发布
    else 目标位于其他Platform进程
        T->>E: PublishTask v12适配后进入同一业务入口
    end
    E->>T: 本地端口或ConfirmTaskBinding核对准确绑定
    T-->>E: 合同及收紧后的原期限
    E->>E: 本机接纳并固定准确插件实例
    E->>P: ExecuteTask握手，先预留任务及输入预算
    P-->>E: 接收准入已建立
    E->>P: 完整交付原始输入
    P->>E: 完整输入后ClaimExecution
    E-->>P: 一次执行授权或明确拒绝
    P->>P: PluginRuntime调用内部Compute或Workflow
    P->>P: 规范化候选并提交唯一正式结果
    P-->>E: 原调用流回传结果正文与实际执行回执
    E-->>T: 逐块中转结果及完整交付事实
    T-->>J: 写入Job预留接收端并通知完整结果
    J->>J: 原子发布结果，再提交Job成功终态
    J-->>H: 结果元数据与拥有型读取租约
    H-->>C: 发送完整原始正文
    H->>H: 实际发送尾部释放读取租约及入口预算

    Note over T,P: Returned、Drained、结果ACK与本跳关闭分别维护<br/>本图只展开成功响应，不规定独立退出报告与响应的先后
```

目录准备不是槽位预留。根接纳后仍可能有界等待容量，实际派发时才预留准确实例。完整根调用即使通过一个同步入口完成，也必须在正文实际进入Job预算时发出交接通知；拒绝接纳时先释放正文再归还HTTP字节预留，不能形成无预算的持有窗口，也不能把HTTP字节预留延长到结果等待结束。结果直接进入预留接收端；Platform 不增加业务解析、重新序列化或完整正文复制。

## 图四：Workflow 子调用与原链回程

父插件不直接选择子插件实例。控制 Task 使用同一根树的冻结发布，并为子调用建立权限、绑定和预留；子调用不再创建一个北向 Job。

```mermaid
sequenceDiagram
    participant W as 父插件Workflow
    participant PE as 父Execution
    participant T as 控制Task
    participant N as Node目录
    participant CE as 子Execution
    participant CP as 子Plugin Process

    W->>W: 子输入准备完成，发起前让出共享activity
    W->>PE: InvokeChildStream：逻辑目标、原始输入、父执行引用
    PE->>PE: 核对本机父执行与插件来源
    PE->>T: 本地业务端口或RPC进入同一子调用准备入口
    T->>T: 核对父权限、根树冻结发布、期限及树额度
    T->>N: 选择准确子实例并预留容量
    N-->>T: 准确目标与预留
    T->>T: 建立子绑定并领取一次转发权
    T->>CE: 本地端口或PublishTask交付子任务
    CE->>T: 确认准确子任务绑定
    T-->>CE: 绑定确认及原期限约束
    CE->>CP: ExecuteTask：预准入后完整交付输入
    CP->>CE: ClaimExecution：领取一次执行权
    CE-->>CP: 执行授权
    CP->>CP: 内部Compute或Workflow产生正式结果
    CP-->>CE: 子结果正文与回执
    CE-->>T: 原调用链逐块中转
    T-->>PE: 原调用链逐块中转
    PE-->>W: 父插件接管拥有型结果
    W->>W: 重新取得activity后消费并继续工作流

    Note over W,CP: 子期限不超过父绑定与根期限<br/>子结果上限来自子实例固定操作能力，不继承父结果上限
    Note over PE,CE: 两个Execution可为同一节点；节点本地连接只缩短通信路径<br/>权限、准确绑定、准入和真实退出合同保持一致
```

子插件仍可执行 Workflow 并继续派生；每一层重复同一受控子调用合同。结果槽、窗口和实际保留字节继续受父 Workflow 预算约束。

## 图五：配置、登记与非权威投影

本图展示连接Platform的插件启动及目录更新，不表示计算请求的执行顺序。有效实例配置从发布声明、实际启用操作及实例选项一次派生；展示状态、登记广告和运行机制读取同一派生结果。无Platform连接的Compute宿主跳过登记，以任务服务准备结果作为就绪依据。

```mermaid
sequenceDiagram
    participant L as 具体插件加载器
    participant G as 插件整代宿主
    participant R as PluginRuntime
    participant E as 执行节点插件目录
    participant S as 执行节点NodeSession
    participant N as 控制Node目录
    participant V as 非权威投影

    L-->>G: 发布声明、可提供的执行器及其资源
    G->>G: 根据实际启用操作建立有效实例配置
    G->>R: 配置所需机制、共享状态和通信端口
    G->>G: 准备任务监听与结果确认能力
    G->>E: 登记冻结实例身份、端点及完整能力广告
    E-->>G: 登记接受
    G->>G: 当前代次登记成功后交付READY
    E->>S: 通知插件目录发生变化
    S->>E: 读取最新完整实例广告
    E-->>S: 拥有型完整实例快照
    S->>N: 必要时登记节点，并提交新序号完整插件报告
    N-->>S: 控制代次与报告确认
    N->>V: 锁外通知目录变化
    V->>N: 在投影线程读取当前完整快照
    N-->>V: 拥有型NodeSnapshot
    V->>V: 异步对账写入；失败独立重试

    loop 租约维护与可信恢复
        G->>E: 插件心跳或原身份重新登记
        E-->>G: 续租或明确拒绝
        S->>N: 节点心跳、重登记或新序号完整报告
        N-->>S: 确认或明确拒绝
    end

    Note over E,N: 实时目录负责调度权威；旧UUID迟到回调不得修改新实例
    Note over N,V: 投影失败不回滚目录，不参与实例选择和容量判断
```

执行节点的监听与登记能力先于插件登记就绪。combined 的本地节点登记完成后才发布控制 HTTP ready；插件进程 READY 与 Platform HTTP ready 是各自代次的就绪事实。

## 图六：资源所有权与整代保活

本图实线仅表示“拥有并负责释放”，不表示调用或执行先后。虚线借用只展示关键关系。控制/执行资源组合可以由现有对象直接组合，不预设五个 Runtime 包装。

```mermaid
flowchart TB
    subgraph Platform["Platform进程"]
        PA["PlatformApp<br/>并发Start / Close / Stop与代次切换"]
        PG["PlatformGeneration<br/>本代资源、首次停止期限、收尾线程与失败保活"]
        PS["本代身份、载荷存储、内部RPC Server"]
        CT["控制资源组合<br/>Node、Task、Job、HTTP与投影"]
        ET["执行资源组合<br/>插件目录、本机执行、节点会话与客户端"]
        RPC["按角色装配的协议服务实现<br/>同一Server对每个描述符只注册一次"]
        PA --> PG
        PG --> PS
        PG --> CT
        PG --> ET
        PG --> RPC
        RPC -.->|"借用正式业务入口"| CT
        RPC -.->|"借用正式业务入口"| ET
        CT -.->|"combined：明确的本地执行端口"| ET
        ET -.->|"combined：明确的登记、授权与报告端口"| CT
    end

    subgraph Plugin["独立Plugin进程"]
        HA["PluginHostApp<br/>启动停止协调与代次切换"]
        HG["PluginHostGeneration<br/>整代资源、READY、首次停止期限与最后释放权"]
        CFG["唯一有效实例配置"]
        IO["本代文件与流资源"]
        RT["PluginRuntime<br/>任务记录与共享准入、活动、退出账本"]
        MECH["内部Compute / Workflow<br/>作者执行器及其算法资源"]
        SV["任务服务、RPC Server与交付确认"]
        REG["登记会话"]
        CLI["任务通信客户端<br/>授权、子调用和最终报告"]
        HA --> HG
        RT --> CFG
        HG --> IO
        HG --> RT
        HG --> SV
        HG --> REG
        HG --> CLI
        RT --> MECH
        SV -.->|"借用运行时至全部尾部结束"| RT
        RT -.->|"报告连接保留至退出确认"| CLI
    end
```

服务描述符来自进程静态生成协议；整代拥有的是服务实现，Server仅借用实现。control 角色不构造执行资源，execution 角色不构造控制资源，combined 才同时构造。图中的双向借用不意味着共享拥有：整代所有者按明确顺序解除通知、等待借用并释放资源。具体算法动态库和后台资源与其实际拥有者一起表达排空责任。

## 图七：取消、真实退出与容量归还

本图展开“Job已经结束，算法可能仍运行”的情形。明确未启动证明可以按既有规则直接收敛；未知退出必须继续保留准确绑定和资源责任。

```mermaid
sequenceDiagram
    participant H as HTTP断连或期限
    participant J as 根调用服务Job
    participant T as Task
    participant N as Node目录
    participant E as 目标Execution
    participant P as Plugin Process

    H->>J: 请求取消或通知等待期限到达
    J->>J: 与成功提交竞争，领取唯一终态责任
    J->>T: 关闭整树调用权限并传播取消
    J-->>H: 有限失败及已知执行事实
    T->>E: 对准确任务与实例请求取消
    E->>P: 请求取消，保留查询和报告入口
    Note over J,P: 业务终态可以先形成；取消接受不证明算法已退出

    P-->>E: 实际执行及插件侧借用退出后报告Drained
    E-->>P: 准确报告确认
    E->>E: 同时核对本机传输尾部与结果收口事实
    E->>E: 满足归还条件后释放本机插件信用
    E-->>T: 报告准确节点执行退出
    T-->>E: 准确报告确认
    T->>T: 同时等待控制侧通信及回调捕获尾部
    T->>N: 满足归还条件后归还节点预留
    T->>T: 根所有者结束且整树调用排空后回收

    Note over T,P: 未确认报告重试原事实；不重新派发输入或重放算法<br/>结果确认、真实退出、通信关闭分别维护
```

每个归还条件由所属账本在其同步边界维护；函数返回、业务回调通知及单个字节计数归零均不能替代真实排空证明。

## 图八：进程停止与失败保活

本图表达所有角色共同遵守的阶段约束。各角色的具体交错顺序见下表，不能用统一遍历Stop隐藏这些顺序。

```mermaid
flowchart TB
    A["首次停止请求：固定本代绝对期限"] --> B["撤销ready与新业务准入，传播取消"]
    B --> C["等待业务写入、实际执行、必要结果确认及退出报告<br/>保持取消、查询、确认和报告通道可用"]
    C --> D{"所需业务与执行事实已收敛？"}
    D -->|"是"| E["按角色偏序排空通信与作者后台资源<br/>在相应前置条件满足后停止监听、会话、通知源、目录及投影"]
    D -->|"否或等待超期"| R["保留本代对象、线程、动态库与借用资源<br/>拒绝启动新一代"]
    E --> F{"全部借用已排空，收尾工作已完成？"}
    F -->|"是"| G["Join已完成的收尾线程<br/>按拥有关系释放本代资源"]
    F -->|"否或等待超期"| R
    G --> Z["本代可销毁；后续启动创建新身份与新一代"]
    R -.-> O["沿原期限观察既有收尾或复核未完成阶段<br/>已完成阶段保留其事实，已关闭监听不重开"]
    O -.->|"业务或执行事实尚未收敛"| C
    O -.->|"仅通信或后台尾部尚未收敛"| E
```

| 角色 | 必须明确表达的停止依赖 |
|---|---|
| control | 关闭根树和准入 → Job写入/完成捕获 → Task执行与传输收敛 → RPC/HTTP尾部 → Node通知源与投影 |
| execution | 关闭业务调用和本机准入 → 实际执行、最终报告及本跳流 → RPC → 出站代理尾部 → 节点会话与插件目录 |
| combined | 关闭双方准入和根树 → Job写入 → 本机执行及最终报告 → 控制Task收敛 → RPC/HTTP尾部 → 执行会话及插件通知源 → Node与投影 |
| plugin | 关闭任务准入并请求取消 → 出站正文流 → Runtime算法/请求/退出报告及其作者资源 → 入站交付与确认 → 出站客户端尾部 → 登记/Server收尾 → 释放执行器与动态库 |

Platform 和 Plugin 各自维护本代首次绝对期限。表中每一项等待都覆盖真实借用；超期保留整代，重试不刷新预算。后续观察不重开已停止的监听，不重放业务。图中回边只表达原收尾的观察与复核，不要求新增通用阶段调度器。作者后台资源、最终报告与监听之间的具体停止依赖由所属进程的整代所有者按上表清楚表达。

## 图九：静态依赖与可选能力

本图仅表达代码依赖，不表达请求执行和返回。实线为必需依赖，虚线为按需使用；叶子表示基础依赖，不能解释为业务流程结束点。图中框是职责，不预设一框一库；域内部的值规则、状态和协议仍分别隔离。

```mermaid
flowchart TB
    PA["Platform装配"] --> PB["Platform业务<br/>Job / Task / Node / Execution"]
    PA --> PRPC["Platform协议适配<br/>HTTP与内部RPC"]
    PH["Plugin宿主装配"] --> FR["framework执行<br/>Runtime与内部机制"]
    PH --> DRPC["Plugin节点协议交付"]

    PRPC --> PB
    PRPC --> NET["公共通信<br/>codec / RPC客户端 / 流与中转"]
    PRPC --> PRIVATE["Platform域内部protocol"]
    DRPC --> FR
    DRPC --> NET

    NET --> PUBLIC["公共v12 protocol<br/>contracts/protocol"]
    NET --> TASK["协议无关任务交付合同<br/>拥有型载荷、结果和回调"]
    PB --> TASK
    FR --> TASK

    FR --> API["framework作者API"]
    ALGO["具体执行器实现<br/>FastAcoustic / Model包与ABI适配"] --> API
    ALGO -.->|"按需选择"| JSON["可选JSON解析"]
    ALGO -.->|"按需选择"| SNAP["可选输入快照"]
    JSON --> API
    SNAP --> VALUE["公共业务值合同<br/>contracts"]
    API --> VALUE
    TASK --> VALUE
    TASK --> INFRA["infra基础能力<br/>payload / storage / 配置 / 日志 / 身份等"]
    SNAP --> INFRA
    NET --> INFRA
    PB --> INFRA
    FR --> INFRA
    PA --> INFRA
    PH --> INFRA
```

- 公共业务值合同不依赖协议、存储或运行生命周期；作者API不暴露Platform、RPC或内部执行账本。
- Platform与Plugin宿主不互相链接实现；线上共享合同不等于共享运行时对象。
- 公共通信不依赖Platform内部Proto或角色实现；域内部Proto只由所属适配层消费。
- 可选JSON解析与后台快照分别链接；核心执行不因其中一项需要而引入另一项。
- 生命周期装配读取业务接口并负责对象保活；业务代码不反向引用App、Generation或完整角色Runtime。

## 图与设计的评审条件

1. 从HTTP请求到响应有完整回程；支撑查询具有返回，业务分支不被误画成多个结束点。
2. HTTP与RPC适配器调用正式业务入口，本地路径不调用RPC对象完成业务准备。
3. 每一项可变事实有明确权威；通知、结果接管、执行退出和释放资源的条件分别说明。
4. 根输入只交接一次，结果保持原始字节及原链回传，读取租约覆盖真实HTTP发送尾部。
5. 类和目录根据上述职责与所有权裁决；不以增加Runtime、Manager、Context或编译目标作为验收。
6. 本轮按R0—R6完整行为阶段实施；完成证据使用本轮统一验证记录，不能复用此前结果。

---

## 本轮落实后的架构目录

目录按真实职责组织；同一域内通过CMake值、状态、协议目标隔离依赖。以下为本轮实现归属，不含文末停止方案中的包装类。

```text
src/platform/
  application/
    PlatformApp.*              整代所有权与并发生命周期入口
    PlatformGeneration.*       三角色装配、固定期限与交错停止顺序
    ControlRuntime.*           直接拥有正式控制组件及其接线
    ExecutionRuntime.*         直接拥有正式执行组件及其接线
    ExecutionPorts.h           跨角色的固定身份、容量和正式调用端口
    CombinedTaskRpc.*          共享Workflow/Report协议路由，独立窄transport目标
  job/
    JobService.*               完整根用例及有界调度
    JobRegistry.* / JobTable.*  完成权、结果原子发布与值状态
    JobExecutor.*              待调度队列与真实完成捕获
    JobTypes.h / JobOptions.h  Job内部合同及策略
  task/
    TaskTree.*                 根子关联、冻结发布、作用域与值规则
    TaskCoordinator.*          绑定、预留、取消及退出信用
    TaskPublication.*          本地/远端正式发布、子流准备与出站通信资源
    NodeExecutionClient.*      准确节点通信
    TaskControlRpc.*           入站协议适配与入站Relay
    TaskInvocationRpcSupport.* / TaskControlRpcBinding.*
    protocol/task_control_v12.proto
  node/
    NodeTypes.h                目录值与NodeSessionOptions/Ports
    NodeDirectory.* / NodeService.* / NodeReservation.* / NodeRegistration.*
    NodeSession.*              登记、心跳、恢复与完整报告
    NodeControlClient.*        远端登记协议适配，不依赖会话实现
    NodeControlRpc.* / NodeProbeClient.* / protocol/
  execution/
    NodeExecutionService.*     本机接纳、执行/投递账本与真实退出
    ExecutionPublication.*     共用正式发布与准确插件通信捕获
    PluginDirectory.* / PluginCatalog.* / PluginService.*
    NodeExecutionRpc.* / PluginInvocationRpc.* / PluginRegistrationRpc.*
    ExecutionControlClient.* / protocol/
  api/                         HTTP收发、路由、领域结果映射和发送租约
  projection/                  非权威运维快照与后台对账
src/plugins/
  framework/
    api/                       作者接口、上下文与候选结果
    application/
      PluginHostApp.* / PluginHostGeneration.*
      PluginInstanceSetup.*    从实际启用操作派生唯一有效配置
      PluginTaskEndpoint.*     完整入站服务组与READY
      PluginProcessMain.* / PluginProcessOptions.* / PluginIdentityResolver.*
    execution/
      PluginInstanceConfiguration.h
      PluginRuntime.*          唯一正式入口、状态装配与作者资源排空
      ComputeRuntime.* / WorkflowRuntime.*  内部执行机制
      RuntimeAdmission.* / RuntimeActivity.* / ExecutionTracker.* / RuntimeDrain.*
    delivery/                  任务RPC绑定、完整交付与有限确认
    registration/              登记会话及通信
    input/                     按需链接JSON解析与输入快照
  model/                       Model包、动态库与ABI适配
  FastAcoustic/                声学执行器、资源池与BTL1
src/contracts/                跨Platform/插件共享业务值
src/contracts/protocol/       公共RPC v12合同
src/transport/                共用执行codec、流/中转和任务通信
src/infra/                    payload/storage、配置、日志、身份等基础能力
test/                         跟随所属域；完整跨域行为用integration/system验证
```

新的Publication承担一次交付、完成责任和通信资源，具有独立业务不变量；ControlRuntime/ExecutionRuntime只做有状态组件组合。
没有重新引入ControlNode/Task/Job/Http/ProjectionRuntime，也没有PluginNodeConnection。
plugins/framework保留，Compute/Workflow不扩展为独立顶层模块。

---

## 此前方案与执行记录（已停止，供对照）

以下内容保留此前决定和工作记录，其中“五项Control能力”等设计假设已进入重新评审，不应继续按其阶段表自动实施。

## 目标与边界

基线为 `90fb241a`，开始实施时 Linux 工作区干净。保留已有业务能力、HTTP v4/RPC v12、数据库格式、Model ABI、BTL1、容量与期限策略；不提交、部署或发布。

本方案替换此前目录草案：保留 `plugins/framework/`，作者合同进入 `api/`；Compute/Workflow 继续作为 `execution/` 内的独立机制，不分别建立业务目录或编译库。目录、目标、对象职责和测试消费者共同验收，不能以移动文件作为完成证据。

## 目标目录与依赖

```text
src/platform/
  application/  PlatformApp、PlatformGeneration、ExecutionRuntime、ControlRuntime
                ControlNodeRuntime、ControlTaskRuntime、ControlJobRuntime
                ControlHttpRuntime、ControlProjectionRuntime
  job/          JobTypes/Options/Table/Registry/Executor/Service、结果存储
  task/         TaskTypes/Tree/Coordinator、执行端口、节点发布客户端
                TaskControlRpc、任务RPC辅助与绑定、protocol/task_control_v12.proto
  node/         控制目录/预留/登记，以及独立编译的登记会话和客户端
  execution/    本机执行账本与插件目录
  api/          HTTP接收、业务适配和发送尾部
  projection/   节点快照的非权威运维投影
src/plugins/
  framework/
    api/           PluginExecutor、PluginExecutionContext、WorkflowContext、ExecutorOutcome
    application/   宿主、实例准备、节点连接、任务端点与进程入口
    execution/     PluginRuntime、Compute/Workflow、准入/活动/退出/排空账本
    delivery/      PluginTaskDelivery、PluginRuntimeRpc、PluginTaskRpcBinding
    registration/  登记会话与通信
    input/         可选JSON解析与输入快照，分别链接
  model/           外部模型包、动态库与ABI适配
  FastAcoustic/    声学插件与BTL1
```

Job 单向依赖 Task；Task 依赖 Node 目录及执行端口，不引用 Job 请求或存储。Task Proto 仅迁位置，线上合同和生成目标不变。Node 的目录、会话、服务端通信、客户端分别编译；执行侧使用登记或协议绑定不引入控制任务状态。

框架作者API只依赖业务合同。核心运行库不依赖可选输入支持。JSON解析和快照分别为 `dcp_plugin_json_input`、`dcp_plugin_input_snapshot`，避免解析库和后台IO依赖互相传播。具体插件不链接 Platform 实现或暴露其 include 根。

## 实现与所有权合同

1. PreparedRootCall 属于 Job 并拥有输入；Task 接纳只消费 requestId、冻结 RootSelection、期限和真实输入长度。根任务ID仍使用同一Job标识。根执行接收、完成和派发提交回调组成 RootExecutionCallbacks，保持同步完成、回滚和尾部寿命。
2. ControlRuntime 按 Node→Projection→Task→Job→HTTP 建立五项拥有型能力。节点移除清理准确实例通道，目录变化通知投影，容量变化同时唤醒Task和Job。构造只保存回调，完整装配后启动。整代停止继续由PlatformGeneration协调。
3. 本地端口统一为 MakeLocalExecutionPorts；control-only 在返回回调前拒绝误用。combined 始终借用同一个ExecutionRuntime，不半配置执行与发布能力。
4. PluginRuntime 统一建立共享admission/activity/tracker并注入Compute/Workflow，唯一提交最终结果；机制的独立消费者仍可使用独立入口。逻辑结果、真实执行、通信关闭及报告接管分别维护。
5. 宿主纯值准备入口冻结广告及实际容量。出站任务通信和登记连接由同一节点连接拥有，入站交付、RPC及Server由任务端点拥有；整代拥有共同文件/流资源与收尾线程，不建立仅转发包装。
6. 先开放接收和确认能力再登记，READY绑定本代。停止先关闭准入并请求取消，保留最终报告和确认通道，所有阶段共用首次绝对期限；失败保留整代、动态库及作者后台资源并拒绝重启。
7. Workflow 保留现有调度方式，逐项准备、派发、消费异常均执行完整批次收尾；父activity、等待计数和窗口字节准确归还，迟到回复仅持有独立状态，父失败保留子执行可能继续事实。

## 问题证据与验收对应

以下证据均以基线 90fb241a 为准，路径为迁移前归属；当前结构由现行架构文档说明。

| 原问题与代码证据 | 本次改善 | 行为验收 |
|---|---|---|
| ControlRuntime.h 直接持有 TaskStream、通道、目录、任务、Job、HTTP、投影及其回调接线；局部改动需同时理解全部声明顺序 | 五项能力分别拥有真实资源，组合根只连接跨能力通知与生命周期 | control-only 误用、投影部分构造回滚、三角色启动/停止及重启、HTTP 发送尾部 |
| platform/job 的值目标同时编译 JobTable/TaskTree，状态目标同时编译 JobService/TaskCoordinator；TaskTypes 中 PreparedRootCall 拥有完整正文 | Job 请求与 Task 元数据分离，独立值/状态/协议目标，Job→Task 单向依赖 | 根接纳失败不建树、根/子调度、结果发布、取消、真实退出及迟到报告 |
| NodeSession 与控制目录同目标，NodeControlClient 与服务端适配同目标 | 登记会话、客户端窄目标独立，消费者显式选择职责 | 登记恢复、控制 UUID 换代、旧回调隔离及通道退役 |
| framework 根作者头与 execution 下的 RPC/JSON/快照混排，核心运行库同时编译可选输入支持 | api/delivery/input 明确归属，JSON 与快照各自链接，核心目标无可选输入依赖 | 独立头消费者、链接/头依赖守卫、JSON 与快照行为、正式插件进程 |
| PluginRuntime 接收外部机制和三组可替换共享账本，宿主重复拼接共享关系 | Runtime 唯一建立共享账本并接管作者执行器，宿主按入站/出站真实资源归组 | 两机制共用 prepared 预算、每操作结果上限、失败保活、READY、停止期限与最终报告 |

这些能力类均拥有独立资源、状态或有效业务行为；未增加纯转发 Adapter/Manager、新继承层次或计算调度算法。
Workflow 的异常收尾在基线已有完整实现，本轮保留其算法，通过现有准备/派发/消费异常、取消、迟到回复及资源归还回归验收。

## 实施阶段与验收

| 阶段 | 工作 | 验收 |
|---|---|---|
| S0 | 核对干净基线、Linux工具和当前测试目录 | 基线与命令证据 |
| S1 | Job/Task接口、文件、协议及消费者迁移 | 单向依赖、接纳/回滚/投递/取消 |
| S2 | Node窄目标、任务绑定及依赖守卫 | 登记恢复、实例隔离、通道退役 |
| S3 | 控制侧五项能力组合 | 三角色启动/回滚/停止/重启与HTTP尾部 |
| S4 | 插件目录、可选输入目标及include边界 | 独立作者/输入消费者、正式程序构建 |
| S5 | 插件共享状态与宿主所有权 | Compute/Workflow/混合/standalone、READY和失败保活 |
| S6 | Workflow完整行为回归 | 异常/取消/迟到/额度/实际退出 |
| S7 | 统一验证和现行文档 | Debug/Release全量、定向Sanitizer、格式/tidy和禁链 |

所有迁移同步更新CMake职责清单、目标依赖、测试源位置和守卫正反例；保持原有禁链强度，新框架目标不能绕过识别。相关手写接口显式参数不超过五个。不保留旧路径转发头或无用途兼容目标。

## 验证与记录

证据目录：`build/verification/architecture-reorganization-20261020/`。保存基线、修改文件、真实argv、退出码、测试选择、日志和未覆盖范围。失败及修复后复验分别记录。

使用 `DCP_BUILD_JOBS=4 ./scripts/build.sh debug|release`，再以 `python3 scripts/run_tests.py <mode> --suite all -- --parallel 3` 全量回归，先用 `--list`核对非空范围。测试在临时目录和独立网络命名空间执行，不停止已有服务。

两模式执行依赖守卫；LLVM18格式、改动生产单元clang-tidy、output检查和git diff --check作为交付门禁。定向ASan/UBSan覆盖平台/宿主生命周期、任务投递、Compute/Workflow、确认恢复、快照IO和动态库保活，保持既有泄漏检查及第三方抑制。

同步architecture/reference/verification和所属README；历史计划不作当前设计或通过证据。TSan、ARM实机、真实部署和性能/RSS压测未执行时明确列为未覆盖。

## 当前执行记录

- S0：WSL默认沙箱曾拒绝访问；经执行权限入口恢复，Linux命令可运行。当前HEAD为90fb241a，开始时无未提交修改。
- S1—S7：实施中，完成证据在实际验证后补录。
