# 2026-10-08 模块职责审查与调整

状态：2026-10-09 本轮职责归位和验证已完成，用户已要求本地提交。

用户要求重新审查全项目模块划分和实现，按职责归属调整，保留已有工作区改动。
按用户要求本地提交，不推送、部署或发布；协议字段、科学计算、结果格式和三种部署角色保持兼容。

## 目标与验收

- 以 Job、任务、节点、插件执行、数据、环境和声学为职责模块；core/runtime/rpc/app 是实现层。
- core 只维护纯值规则；runtime 维护同步、资源和完整行为；rpc 适配传输；app 创建、注入和总生命周期。
- Job 发布状态与存储流程归 Job；任务输入发布和取消释放归任务协调；数据读取租约归数据运行时。
- 运行时接口和代码不引用 RPC、protobuf 或 app；平台不依赖插件宿主和科学业务。
  bthread 随上游 brpc 打包附带的 protobuf 链接只作为外部依赖事实，不能授权引用协议类型。
- 检查构建依赖、实际头依赖和生产调用者；验证本地/远程、数据引用、取消、失败回滚和真实排空。

## 阶段

1. 已完成全项目目标/接口和 230 个生产手写文件的层依赖审查，保留既有修改并建立 Debug 基线。
2. 已迁移运行时端口、配置和数据读取合同，消除核心和传输消费者的错误职责依赖。
3. 已将 Job 结果发布、任务输入发布与取消释放从 app 迁回所属运行时，完成实际消费者与回归。
4. 已补强依赖守卫和模块说明，完成两配置全量回归、专项内存检查和所选静态分析。

风险主要是完成闭包、数据租约与状态监听的释放顺序；不把业务终态当作实际执行退出。
新增结构只用于已有职责、所有权和真实替换需求，不按流程步骤新增 Host/Manager 容器。

## 当前审查结论

- JobTypes 已只保留 Job 纯值合同，JobExecutionPort 归 runtime/job；TaskCoordinator 改用独立 TaskExecutionPort。
  TaskServiceOptions 归执行运行时，节点执行客户端直接依赖 WorkerDispatchTarget 与执行合同。
- JobRegistry 统一维护 inline/引用结果的发布、取消条件、完整数据身份复核和终态提交。
  注入的 ResultReader 返回拥有型 DataReadLease，Job 不依赖 DataClient 或 protobuf。
- TaskCoordinator 在根/子任务绑定后统一发布大输入，根取消与准确子树取消撤销相关数据来源权。
  真实执行和调用尾部仍决定信用归还，发布失败使用未启动证明，不能提前释放仍在运行的计算。
- DataReadLease 的有界读取、完整字节获取和 SHA-256 校验归数据 runtime；DataClient::ReadSession
  拥有 RPC、Release 与传输许可。DataRpc 维护本实例端点绑定和独立存储/传输指标聚合。
- app 在启动前选择本地/远程授权、报告和子调用端口，回调直接借用相应模块。
  启动失败且实际执行未排空时保留整代资源、关闭准入、拒绝重启，并允许实际退出后重试 Stop。
- 平台插件客户端不再包含插件宿主头；无消费者的旧 v3 PluginConstants 已删除，默认值归对应客户端。
- 节点会话已有 runtime/node/NodeSession；远端 MasterSession 提供 RPC 适配，沿用并验证。
- 声学合同、准备、求解、环境读取已有独立目标；既有声学协议与传输错误调整保留，不重排目录。
- 模块边界以现行架构、实际源文件和目标依赖为证据，历史验证不作为本轮通过结果。

## 行为回归与守卫

- 新增数据租约读取：二进制分块、完整摘要、截断/损坏/异常、边界输入及实际租约保活。
- 新增 Job 引用结果：流式发布、来源身份失配、生产者失败、读取期间取消、容量和租约释放。
- 新增任务输入：根与子任务外置、发布失败不派发、根/子取消撤销来源且保留实际执行信用。
- 新增 App 启动回滚：远端已开始非协作 Compute 时注入启动失败，验证资源保留、拒绝重启及退出后排空。
- 新增本实例数据解析：本实例直接绑定端点，其他生产者不能复用该端点。
- 依赖守卫新增运行时直接/传递禁链、全平台手写源文件选择和实际头闭包，覆盖未编译头及缺失对象失败。
  bthread 打包例外只匹配上游 protobuf 库，不放行自有 RPC、协议目标或另一条独立协议依赖链。
- 全量回归中一个既有插件测试曾以完成通知推断会话预留释放；现改为观察 RuntimeAdmission 的实际归还事实。
  生产运行时的完成尾部合同未削弱，两配置全量复验均通过。

## 验证记录

- 基线 `./scripts/build.sh debug`：退出 0，生产目标无需重编译。
- 正式 `./scripts/build.sh release`：退出 0。
- `./scripts/run_tests.sh debug --xml -- --parallel 3`：102/102 通过，含科学参考、安装包与真实进程链。
- `./scripts/run_tests.sh release --xml -- --parallel 3`：102/102 通过，同样覆盖完整安装与业务链。
- 最后仅修改测试的 optional 缺失处理后，两配置单独复验 dcp_platform_task_coordinator_test，各 1/1 通过。
- `python3 test/scripts/test_target_dependencies.py`：29/29 通过；实际 Debug/Release 图与头闭包守卫均退出 0。
- `./scripts/verify.sh format <本轮 27 个手写文件>`：通过；最后测试修正的单文件格式复验通过。
- `./scripts/verify.sh tidy --mode debug <本轮 12 个编译单元>`：仅测试 optional 访问出现两条阻断；
  改为显式缺失分支后单独复验该单元退出 0，其余未变单元无阻断。复杂度、冗余初始化及部分拥有型参数提示
  已审查，不为指标机械拆分装配函数或测试宏。完整初次诊断保留在 build/verification/module-ownership/tidy.log。
- ASan/UBSan：21/21 通过，27.47 秒，覆盖数据读取/Job/Task/App/插件运行时和 M1、DataRef、取消、嵌套、
  完整声学三拓扑；日志 build/verification/module-ownership/asan.log，detect_leaks=1、halt_on_error=1。
  只沿用既有 BrpcLeak.supp，没有新增或扩大抑制。
- `git diff --check`：退出 0。

## 验证边界

本轮未运行新的 TSan、aarch64 实机、多机器测试或性能测量；Conan 共享依赖未重新插桩。
全量测试和依赖审查不等于逐行形式证明或零复杂度提示。用户数据、离线缓存、科学公式与既有协议字段保留。
本轮范围内没有尚未完成的职责迁移或阻断检查。
