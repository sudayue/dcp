# DCP 仓库协作规范

本文件是本仓库的人类与 Agent 协作入口。所有交流使用中文；代码注释、日志、错误信息和提交描述默认使用中文。
协议字段、API、标识符、行业术语和外部要求的文本保留约定写法，不破坏兼容性。

## 任务边界与工作流程

1. 开始前检查工作区状态，阅读相关模块 README、现行架构和涉及的接口；保留用户已有改动。
2. 明确目标、修改范围和验收条件。简单任务直接执行；跨模块任务先列出阶段、依赖、风险和验证方式。
3. 每个阶段形成可验证的完整行为，同步实现、调用者、必要测试和现行文档；不要只改接口声明。
4. 按影响范围执行最小充分验证，报告实际命令、结果与未覆盖范围。完成目标后及时停止。
5. 范围外的问题只记录级别、影响和建议；若直接阻塞任务，说明阻塞关系并交由用户决定是否扩展。

- 已授权范围内的常规文件读写、可逆修改和验证直接执行，不重复请求编辑许可；工具权限以实际环境为准。
- 不覆盖、回退或清理无关改动；不擅自执行 clean、破坏性 Git 操作、部署或发布。
- 多阶段计划应记录目标、非目标、涉及模块、接口/兼容性影响、验收标准和剩余事项。
  优先续写已有任务文档；仅在需要跨会话交接或用户要求时新增持久化计划。
- 现行架构文档描述当前设计，随设计变更更新；历史计划、发布说明和整改归档不是当前完成证据。
- 只在用户或适用规则明确要求时使用子 Agent；委派时划定文件边界，避免并发修改同一文件，最终统一验证。

## 项目地图与事实来源

DCP 自有代码使用 C++20（GCC/G++ 13+）、CMake 3.16+、Ninja、Conan 2、brpc、protobuf、gflags、yaml-cpp 和 GTest/CTest。
版本以 `VERSION` 为准，依赖以 `conanfile.py` 和 `cmake/DcpDependencies.cmake` 为准。

```text
Client --HTTP v4--> Platform(control) --PublishTask RPC--> Platform(execution) --ExecuteTask RPC--> Plugin Process
Platform(execution) <--Claim/Report RPC-- Plugin Process
Client --HTTP v4--> Platform(combined) --ExecuteTask RPC--> Plugin Process
Platform(combined) <--Claim/Report RPC-- Plugin Process
```

| 位置 | 职责与阅读入口 |
|---|---|
| `src/platform/application/` | 唯一 PlatformApp，装配 combined/control/execution |
| `src/platform/job/` | Job 请求、排队、结果预留与发布；单向调用 Task |
| `src/platform/task/` | 任务树、统一根/子目标预留、执行协调及所属通信适配 |
| `src/platform/node/` | 节点目录、租约、登记会话及所属通信适配 |
| `src/platform/execution/` | 本机准入、scope、插件目录、转发和真实退出 |
| `src/platform/api/`、`projection/` | HTTP v4；非权威运维快照投影 |
| `src/infra/storage/`、`payload/` | 文件事务与读取权、纯正文载荷及完整接收 |
| `src/transport/` | 公共执行 codec、任务通信与请求保活 |
| `src/contracts/` | Platform 与插件共同遵循的业务值合同，不管理运行生命周期 |
| `src/contracts/protocol/` | 跨 Platform/插件的公共线上合同（独立生成目标；版本唯一来源为 `cmake/DcpRpcVersion.cmake`） |
| `src/plugins/framework/` | 作者接口、统一执行及子调用、登记与进程装配 |
| `sdk/` | 插件 SDK 安装导出、公共依赖唯一声明与仓外消费入口；阅读 README.md |
| `plugins/acoustic/src/`、`plugins/model/src/` | 两个正式独立插件进程及具体加载器 |
| `src/infra/` | 配置、日志、身份和网络基础工具 |
| `test/` | 模块级 unit/integration/system、脚本合同测试和性能探针 |
| `resources/db/` | 当前静态身份库 Schema 与基线数据 |
| `scripts/` | 构建、测试、质量检查、打包与部署入口 |
| `docs/architecture.md` | 当前架构、身份/路由、依赖和生命周期合同 |
| `docs/reference.md` | 开发、接口、配置与部署参考 |
| `docs/verification.md` | 验证矩阵、工具版本、命令和结果边界 |

只阅读任务涉及的部分，不把历史归档或外部项目约定直接复制为 DCP 约束。

## 架构与领域约束

- 目录按业务组织，application 装配值规则、有状态服务和协议适配。值目标不引用同步、传输或装配实现；
  状态目标管理锁、线程和生命周期，协议类型留在 transport 目标。职责以 cmake/DcpModules.cmake 为准。
- 公共 C++ 业务值合同属于 `contracts`；只有跨 Platform 与插件共享的合同上移，业务内部状态仍由所属模块维护。
  合同允许无状态基础校验，不依赖存储、协议通信或运行生命周期实现。
- 公共能力通过 `dcp_protocol_*`、`dcp::config`、`dcp::log` 等窄目标传播。
  不为修复编译错误给值目标重新引入传输层依赖。
- 公共 Proto 属于 `src/contracts/protocol/`，平台内部 Proto 归 node/execution/job/api 的 protocol 子目录；
  FastAcoustic 的CBOR由plugins/acoustic/algorithm独立output目标统一输出，具体插件仅运行适配和透传；不提供 JSON 结果编码。
  独立解码器只依赖TinyCBOR、STL及轻量结果标识，不链接原核；旧声学 Proto 仅在隔离测试参考中保留。
  共用 `cmake/DcpProto.cmake`，各文件仅生成一次，protoc 来自 `protobuf::protoc`。
  protobuf 类型停留在协议适配层；北向 HTTP 使用独立 brpc 1.18 HTTP Server + nlohmann/json，
  api/protocol 的空消息仅供服务注册，不作为北向业务合同。HTTP 与内部 RPC 保持独立监听和停止顺序。
  HTTP Server 只注册 api 的 default_method 入口，由 DCP 按原始 URL 分派 HTTP v4；就绪探针为 /api/dcp/v4/status，
  不使用 REST 映射；请求头阶段按入口组接纳并安装渐进读取器，正文完整成功后才进入业务。
  已知正文长度在头阶段校验并预留，共享字节预算覆盖接收预留与 DCP 正文处理尾部；chunked 按实际增量申请。
  框架解析上限由进程 max_body_size 控制，Platform 与插件进程统一设为 4 MiB；HTTP 应用正文上限同为 4 MiB，
  两者职责独立，内部较大正文通过不超过框架上限的独立 Stream 消息分块传输；
  接收绝对期限从请求头进入 DCP 起算，读中超限、接收超时或停止断连且不提交部分正文；预算不是进程 RSS 硬上限。
  原始正文直接构建并移动交付，不增加业务正文解析、格式转换或重新序列化；下载租约保留到实际发送尾部。
- Platform与Plugin宿主不互相链接实现；combined在同一PlatformApp装配正式控制/执行组件，本地直接派发。
  三角色共用任务状态、会话恢复与故障合同，明确的跨模块集成测试可以组合正式组件。
- 算法在独立 Plugin Process 中执行。Platform不直接加载算法库，也不扫描、解压或拉起插件进程。
  Model 包使用 `model_info.json + lib/`；Builtin 由具体程序和执行器组成。
- `plugin_id` 是逻辑实现身份，`version + operation/encoding` 确定执行选择，
  `instance_id` 是一次进程实例身份，`instance_name` 仅用于运维展示。
  旧实例的延迟回调不得修改同 endpoint 上的新实例。
- `PluginDirectory` 是执行节点实时实例/租约/路由的权威；受管`platform_runtime_v15.db`仅是单向运维投影。
  Schema 12 `plugin.db` 的静态身份访问集中在 `PluginIdentityResolver`，不得用运维投影参与调度。
- CMake 使用目标级依赖和告警；手写目标保持 `dcp::warnings`，不得全局关闭 `-Werror`。
  生成 Proto 的豁免只作用于生成目标。目标平台以 `CMAKE_SYSTEM_PROCESSOR` 为准，支持 x86_64/aarch64。

## 设计、所有权与并发

- 默认按领域职责组织对象，将相关业务状态、行为和不变量集中封装，由职责明确的对象协作完成业务流程。
  对外方法表达业务意图，避免调用方反复传递内部状态或拼接本应由对象维护的操作顺序。
  对象设计遵守既有分层，锁、线程和运行生命周期仍由有状态服务/application 管理。
- 保持模块高内聚和结构完整，不按流程步骤机械拆分类或文件，不为缩短函数或满足指标增加间接层。
  同一职责内优先用对象的私有方法组织实现；具有独立职责、清晰接口和独立变化原因时再拆分。
- 优先使用组合，仅在存在真实的行为替换需求时使用继承和运行时多态，不为套用设计模式建立抽象层级。
  纯计算、无状态的数据转换和局部算法可使用普通函数与值类型；按场景选择表达方式，不强行类化。
- 优先值语义、RAII 和标准库。仅在类型能表达业务含义、不变量、所有权或生命周期时引入抽象；
  不为缩短名字或假想扩展创建单字段包装、Manager、Factory 或 Interface。
- 外部输入先校验/转换，再进入有效领域对象和核心计算。不要在每层重复校验已建立的不变量。
  使用现有错误约定处理可失败操作，不用运行时断言代替输入校验或错误处理。
- `std::optional<T>` 表达正常缺失；多种业务结果使用明确的结果类型。
  确定且有效的计算优先返回普通值；optional 成功时直接返回值，缺失时返回 `std::nullopt`。
- 禁止嵌套三元表达式；复杂选择使用清晰的 `if/else`。函数名只表达动作和必要对象，
  条件、失败行为、副作用写入接口注释，例如 `FailPendingJob`。
- 使用 `unique_ptr` 管理独占所有权，只有确实共享生命周期才使用 `shared_ptr`。
  裸指针/引用仅表示借用；`string_view` 不得越过其底层存储生命周期。
  禁止裸指针拥有资源、C 风格数组作为数据成员、宏定义常量。
- 回调可能立即执行也可能异步执行，完成权只能交付一次；回调在内部锁外执行，异常在边界隔离。
  请求状态必须覆盖 Controller、response、Channel、permit、动态库等被借用资源的整个使用期。
- `Start/Stop` 串行化、幂等并支持失败回滚；按照依赖顺序启动、逆序释放。
  禁止在完成回调内调用等待自身排空的 Stop；具体 Close/Stop 顺序以架构文档为准。
- 多字段不变量用同一个同步边界维护，不把多个 atomic 当作整体事务。
  纯值规则的时间判断接收显式时间点；时钟采样、锁和等待留在外围。
- 新依赖须提供 STL 无法合理替代的能力，优先轻量、可靠且活跃维护的库；通过 Conan 声明。
  外部 FastAcoustic 原核和 Model 算法包保持 C++17；不因采用其他项目的配置新增运行时依赖。

## 编码规则

### 可理解性审查

日常设计与审查同时遵循 [代码可理解性标准](docs/readability.md)。重点是读者能否从接口和局部实现确定
业务含义、合法状态、资源归属与失败行为；格式通过、函数短或类多不能代替这一判断。

- 相关状态及其迁移由同一职责对象维护；独立生命周期分别表达，不把执行退出与完成通知混成一个状态。
  多个 bool、optional 或空值共同编码业务结果时，应说明合法组合，优先使用已有明确结果类型。
- 调用中的重要布尔事实、多个同型参数和占位空值应可直接理解；需要反查声明才能判断关键语义时，
  使用具名局部值、已有领域类型或承载相关字段的值类型，不为每个参数创建包装类。
- 同一字段在使用期间保持业务含义和单位；临时数据与最终结果明确区分，复用缓冲时维持既有内存预算。
- 同一业务规则有一个明确维护位置；跨信任边界和阻塞操作前后的必要复核保留并说明原因。
  枚举转换显式表达成员关系，容量系数注明所覆盖的同时存活资源。
- 改变职责、状态或同步机制时同步核对接口注释与模块 README；科学代码补齐符号、单位和公式来源。
- 审查意见须给出具体理解成本和保留行为的改法；复杂度指标只定位候选，不为消除提示机械拆分。
  每次相关改动落实对应规则，不把既有问题自动扩大为全仓重构。
- 以本次涉及的完整行为和规则变化验收：核对语义维护入口、必要边界、失败/竞争及实际资源释放。
  问题清单关闭、标准文件存在和局部测试通过，均不能代替整条行为的解释与相应验证证据。

机械格式以 `.clang-format` 为准，静态分析以 `.clang-tidy` 为准，编辑器基础设置以 `.editorconfig` 为准。
工具基线为 LLVM 18；格式/命名调整只覆盖当前任务涉及的手写文件，不顺带重排全仓库。

### 命名

| 对象 | 规则 | 示例 |
|---|---|---|
| 类型、函数、方法 | PascalCase | `JobService`、`SubmitJob` |
| 文件 | PascalCase + `.h/.cpp`；既有外部 ABI/插件文件名按合同保留 | `JobService.cpp` |
| 参数、局部变量、公开数据成员 | camelCase | `timeoutMs`、`routeKey` |
| 私有/受保护成员 | `m_` + camelCase | `m_jobRegistry` |
| 编译期、全局、静态常量 | `k` + PascalCase | `kConnectTimeoutMs` |
| 枚举类型/枚举值 | PascalCase / `k` + PascalCase | `JobStatus::kRunning` |
| 类型模板参数 | 有语义的 PascalCase | `TValue`、`TCallback` |
| 命名空间 | 小写，可用下划线分词 | `dcp::execution_contract` |
| Proto 消息/字段 | PascalCase / snake_case | `SubmitJobRequest`、`input_payload` |
| CMake 目标和产物 | snake_case | `dcp_master_core`、`dcp_model_host` |

普通局部 const 变量仍用 camelCase；新常量遵循现有主流的 `kPascalCase`，历史 UPPER_SNAKE_CASE
仅随相关代码修改逐步统一，不做无关重命名。外部 API 覆写和生成代码保留原名。

名字应说明业务用途，避免无意义单字母和过度缩写；循环计数器、数学坐标和标准物理符号可例外。
接口改名时同步更新声明、实现、调用者和测试。不要仅为满足长度/复杂度指标拆出无意义包装。

### Include、格式与注释

- Include 顺序：对应头文件（存在时）→ 标准库 → 第三方/系统头 → 其他项目头，各组空一行、组内排序。
  标准库与第三方用 `<>`，项目头和生成 `.pb.h` 用 `""`。
- 同目录头只写文件名；跨目录路径相对所属 target 暴露的 include 根，不添加无效的 `src/` 前缀。
- `.cpp` 有对应头时将其放首位；Main、测试等无对应头的文件不创建空头来满足规则。
- 4 空格、120 列、命名空间不额外缩进；函数/类/结构体/枚举大括号换行，控制语句/命名空间不换行。
  构造初始化列表每项一行、逗号前置；保留简短类内函数的现有格式。
- 长函数签名在左括号后换行，参数续行缩进 4 空格，不与首个参数所在列对齐；能放入同一续行的参数保持同行。
  长函数调用及花括号初始化列表沿用 `.clang-format` 的同类规则，短签名保持单行。
- 头文件使用传统 include guards：`DCP_<MODULE>_<FILE>_H`，不使用 `#pragma once`。
- 接口用中文 Doxygen 说明行为、参数、返回值、错误及必要的生命周期约束。
  复杂逻辑解释原因与不变量，物理公式注明含义；不写复述代码的注释。
- C++20 优先使用 `override`、`= default/delete`、`enum class`、range-for、结构化绑定等表达意图；
  不为使用新语法改变原有合同。

## 测试与交付

- C++ 测试文件为 `<模块名>Test.cpp`，位于 `test/<模块>/<unit|integration|system>/`，
  目标为 `dcp_<模块>_<名称>_test`；集成测试辅助代码放匿名命名空间。
- 脚本合同测试沿用 `test/scripts/test_*.py`，通过 `dcp_add_script_test` 注册。
- 测试必须验证具体行为：状态迁移、边界输入、失败、容量、回调重入、停止/重启等。
  头文件中的模板或 inline 行为通过消费者测试验证，不因实现位于头文件而跳过。
- 行为变更增加必要回归；纯文档/格式修改不添加无意义测试。新增工具验证其失败路径和选择范围。
- 使用 `./scripts/build.sh` 和 `./scripts/run_tests.py` 作为构建/测试入口；
  已配置环境中的专项目标或诊断可以使用底层 CMake/CTest，交付时说明范围。
- 每阶段检查改动文件格式、必要编译和相关测试；公共接口、协议、生命周期、CMake 或依赖变更扩大到消费者/集成。
  合并、发布或明确要求时执行完整检查；Sanitizer 按内存/并发风险选择，不默认跑全部配置。
- 已通过的检查，仅在后续修改影响结论时重跑。不得把旧结果、空测试选择或带阻断错误的输出当作通过。
- 提交采用 `<type>(<scope>): <中文描述>`；type 为 feat/fix/refactor/docs/test/chore/style，
  不附加 AI 署名或生成记录。仅在用户要求或当前交付流程明确包含时提交。

## Architecture and refactoring rules

- 优先消除真实缺陷、重复状态、不合理依赖和冗余逻辑。
- 优先简化现有实现，不以增加抽象为默认解决方案。
- 不为假设性扩展引入接口、继承层次或框架。
- 不机械拆分函数、类、文件或目录。
- 不引入仅转发调用的 Adapter、Manager、Wrapper。
- 数据结构围绕真实业务不变量设计，避免无意义 getter/setter。
- 参数校验只在可信边界进行，异常在合适位置处理。
- 自有函数显式参数最多 5 个。
- 自有代码使用 C++20，外部原核和 Model 兼容夹具固定 C++17；遵守项目 clang-format 和 clang-tidy 配置。
- 修改必须保留业务能力，不要求保留历史实现细节。

## Refactoring acceptance criteria

每项重构必须回答：
1. 原来的问题是什么？有何代码证据？
2. 修改后改善了什么？
3. 是否增加了不必要的抽象、状态、依赖或间接调用？
4. 如何验证行为没有退化？

无法回答上述问题时，不应实施该重构。

常用命令和完整验证矩阵见 [docs/verification.md](docs/verification.md)。
