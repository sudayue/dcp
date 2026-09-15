# brpc 职责边界迁移记录

## 当前模型与保留合同

Master 的 WorkerService、JobRegistry，Worker 的 PluginDirectory、TaskService 和 PluginRuntime 同时维护业务状态与同步机制。Master/Worker core 还编译 RPC、HTTP 和 App，导致 brpc/Proto 传递进入业务目标。

保持 HTTP、v2 Proto、配置、程序名称、插件 ABI、容量、超时、错误分类及 localhost RPC 路径。网络计算及 Probe 保持锁外执行；不改变执行线程机制。

## 模式决策

| 边界 | 问题 | 模式 | 保留 | 删除 | 验证 |
|---|---|---|---|---|---|
| Job/Worker/Plugin 目录 | 规则与同步混合 | Evolution；概念成立，局部补丁无法切断依赖，无需重写模型 | 状态、路由、TTL、预算 | 外围重复状态和规则 | 纯核心测试、既有服务回归 |
| 容量预留 | 原子槽位向核心传播同步 | Evolution | move-only、旧实例存活、精确释放 | 核心原子计数 | 并发及旧预留释放 |
| 注册 | RPC 拥有票号协调 | Evolution | 锁外 Probe、票号与提交原子性 | RPC 内的票号状态 | 注册竞态测试 |
| Plugin 执行 | 业务准入与线程混合 | Evolution | 真实退出归还槽位、看门狗及宿主生命周期 | Runtime 内重复准入规则 | 容量、超时、停止测试 |
| 通信与装配 | 第三方公开依赖过宽 | Evolution | 网络及进程合同 | core 的 RPC/App 源与链接 | 独立链接门禁、端到端测试 |
| 算法、执行线程机制 | 本次目标不要求变化 | Keep | 既有实现 | 无 | 既有回归 |

## 所有权及锁顺序

每份业务表由一个外围服务持有。核心仅操作普通值和显式时间点。注册协调锁先于目录锁；Probe 在二者之外。目录操作返回快照后，外围在目录锁外写 SQLite 或通知回调。预留共享持有目录所有者，释放经同一目录锁。Plugin 执行线程继续持有 Runtime、执行器及动态库直到算法真正结束。

## 阶段与证据

按用户计划执行 0–5 阶段。原始日志暂存于 `/tmp/dcp-baseline-*.log`，最终在本记录汇总实际运行结果；未运行的检查不计为通过。

### 阶段 0

- Debug/Release：`./scripts/build.sh debug`、`./scripts/build.sh release` 均通过。
- Debug 完整测试：允许 localhost socket 后，59/59 通过。受限沙箱内的 socket 创建失败是环境限制。
- 原依赖门禁通过；它尚未禁止 core 依赖 brpc。
- 两个 Release 路由基准各运行五轮，原始数据见 `baseline-benchmarks.json`。使用原生产同步入口、10000/16/100000 参数。

### 目录组织调整

按用户反馈，提取类型继续放在现有 Job、Worker、Plugin、Task 等业务目录，不新增 Domain 目录。纯核心由显式 CMake 源文件归属与依赖门禁约束。

### 阶段 1：Master 状态核心

- JobTable 位于 Job 目录，WorkerDirectory 位于 Worker 目录。目录和 Job 表没有锁、线程或隐式时钟采样。
- WorkerReservation 共享持有 WorkerDirectoryOwner；预留与归还容量均经该所有者的原 bthread 锁。旧令牌不接触替换后的槽位。
- 删除 JobRegistry 和 WorkerService 原状态容器与原子容量计数；投影在目录锁外处理。
- Debug 构建通过，完整测试 60/60 通过。新增预算/时间边界、纯目录、预留晚于服务销毁及 move assignment 验证。

### 阶段 2：Worker 状态核心

- PluginCatalog 与 TaskAdmission 放在现有 Plugin、Task 目录，分别由 PluginDirectory 与 TaskService 同步拥有。
- PluginService 接收执行函数；生产 App 接线显式移除与停止时的通道清理，保留原触发点。
- 注册日志移到目录锁外；查询不新增清扫。TaskService 保留标准库互斥量、条件变量及 RAII permit。
- Debug 构建通过，完整测试 61/61 通过。新增核心身份替换、精确 TTL、任务停止排空测试。

### 阶段 3：注册与通信边界

- Master/Worker 注册协调组件拥有票号和协调锁，RPC 只转换协议字段。锁顺序仍为注册协调锁→目录锁，Probe 在锁外。
- Master/Worker 拆出 runtime、rpc、app 目标。WorkerClient、PluginClient、MasterSession、RegistrationSession、HTTP Server 与 App 用不完整类型/PImpl 隐藏实现。
- 配置抽出普通值头文件，测试显式补充 Proto、RPC、brpc 依赖。Standalone 链接正式 app 目标。
- Debug 构建通过，注册竞态、客户端缓存、RPC、HTTP 及生命周期回归通过；一次 Standalone Worker 端口监听失败，单独复跑通过，最终全套会再次验证。

### 阶段 4：Plugin 策略与装配

- `PluginExecutionState` 是运行/等待容量、输入/结果约束和故障/停止状态的唯一业务实现。
- Plugin 拆为 core/runtime/rpc/app；宿主链接 app，执行线程和看门狗仍由 PluginRuntime 管理。未修改插件 ABI、算法、Proto、数据库 Schema 或 Conan 版本。
- Debug 构建及 Plugin 核心、运行时、看门狗、宿主、注册和端到端相关回归通过；最终完整 Debug/Release 结果在下方汇总。
- 同步和异步仍沿用原执行机制，没有新增线程池、入口队列或全局线程配置。
