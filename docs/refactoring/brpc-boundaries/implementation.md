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

### 阶段 5：门禁、清理与最终证据

- 核心独立目标：`dcp_master_core_test`、`dcp_worker_core_test`、`dcp_plugin_core_test`，均实际调用业务实现。
- 门禁从 CMake 图及别名追踪传递依赖，检查实际 Ninja 头依赖、链接命令和 ldd 加载库，缺失记录即失败；另检查生产源文件重复归属。检查器自身 13 项回归通过。
- Debug/Release CI 均调用扩展后的同一门禁。构建、测试和打包脚本使用现有目标发现方式，没有新增硬编码名单。
- `WorkerReservation` 移到独立 runtime 文件，核心合同不再包含外围所有者；槽位定义只在核心实现中可见，调用方不能修改内部计数。
- 删除外围旧状态容器、计数、预算/准入规则和 RPC 内的票号状态；不保留重复生产实现或临时兼容分支。测试链接按实际 runtime/rpc/app/协议需求声明。

## 最终验证（2026-09-16）

环境：x86_64，GCC 15.2.0，C++17，Ninja，Conan 锁定的 brpc 1.17.0 / protobuf 3.21.12。未改依赖版本。

| 验证 | 实际结果 |
|---|---|
| `./scripts/build.sh debug` | 通过，无新增编译警告 |
| `./scripts/run_tests.sh debug` | 61/62；唯一失败为既有 Standalone 相邻端口冲突，随后 `--regex dcp_standalone_app_lifecycle_test` 单独复跑通过 |
| `./scripts/build.sh release` | 通过，无新增编译警告 |
| `./scripts/run_tests.sh release` | 62/62 通过 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 通过 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 通过 |
| 修改过的 75 个 C++ 文件 `clang-format --dry-run -Werror` | 通过 |
| `git diff --check` | 通过 |

业务、注册交错、容量、旧实例隔离、通道存活、慢计算期间目录查询/心跳与回调重入、宿主看门狗、启动回滚和端到端测试均已运行。独立核心实际编译和链接不包含 brpc、bthread、butil、protobuf 或协议目标。实际目标图见 [target-dependencies.json](target-dependencies.json)，职责图及停机顺序见 [architecture.md](../../architecture.md)。

### 性能

两个原 Release 基准仍经过正式同步入口，参数均为 `10000 16 100000`，同机、同日志设置，各五轮。表中分别取五轮 median_ns 和 p99_ns 的中位数，单位 ns：

| 路径 | median 前→后 | 变化 | p99 前→后 | 变化 |
|---|---|---|---|---|
| Master | 365 → 373 | +2.19% | 451 → 469 | +3.99% |
| Worker | 260 → 260 | +0.00% | 342 → 336 | -1.75% |

第一轮迁移结果的 Master median 为 399 ns、p99 为 521 ns。定位到预留时复制目标、Target() 再次复制的额外开销后，移除重复目标快照，改为从不可变旧槽位按需返回值；归还容量仍经外围锁。两组复测的 median 为 371/373 ns、p99 为 501/469 ns，尾部存在波动，没有稳定超过 10% 的退化。此结论只覆盖本机该负载，不代替并发测试或吞吐量验证。

原始数据全部保留：[基线](baseline-benchmarks.json)、[优化前](before-reservation-cleanup-benchmarks.json)、[首次复测](first-cleanup-benchmarks.json)、[最终五轮](final-benchmarks.json)。

### ASan / UBSan

使用现有 Debug Conan toolchain 配置 `build/asan`，手写代码开启 `-fsanitize=address,undefined -fno-omit-frame-pointer`，链接使用 `-fsanitize=address,undefined`。未禁用泄漏检查，未增加 sanitizer suppression。

运行三个核心测试、WorkerService、WorkerClient、TaskService、PluginRuntime、WorkerApp 和 Standalone 生命周期共 9 个测试目标：5/9 完全通过。四个包含 brpc Server 的目标，其业务断言全部通过，但 LeakSanitizer 报告以下分配而使进程非零退出：

| 目标 | LSan 报告 |
|---|---|
| `dcp_master_worker_client_test` | 528 bytes / 6 allocations |
| `dcp_worker_task_service_test` | 352 bytes / 4 allocations |
| `dcp_worker_app_lifecycle_test` | 2464 bytes / 28 allocations |
| `dcp_standalone_app_lifecycle_test` | 176 bytes / 2 allocations |

分配栈指向现有 brpc 的 `src/brpc/server.cpp:925` 及 `src/bthread/key.cpp:447`，均属于 keytable pool。该 brpc 源码在分配处明确说明池按设计保留，并依赖其 sanitizer 编译注解；本次使用的是既有未整体插桩的 Conan 依赖。未观察到 AddressSanitizer 非泄漏错误或 UBSan runtime error；不能据此宣称完整 sanitizer 门禁通过。

复现命令：

```bash
cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build/debug/conan_toolchain.cmake" \
  -DBUILD_TESTING=ON -DDCP_USE_CONAN=ON \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined'
cmake --build build/asan --target dcp_master_core_test dcp_worker_core_test dcp_plugin_core_test \
  dcp_master_worker_service_test dcp_master_worker_client_test dcp_plugin_runtime_test \
  dcp_worker_task_service_test dcp_worker_app_lifecycle_test dcp_standalone_app_lifecycle_test -j8
ctest --test-dir build/asan --output-on-failure \
  -R 'dcp_(master_core|worker_core|plugin_core|master_worker_service|master_worker_client|plugin_runtime|worker_task_service|worker_app_lifecycle|standalone_app_lifecycle)_test'
```

### 范围外问题与未验证项

| 问题 | 级别 | 影响与建议 |
|---|---|---|
| Standalone 测试用 `workerControlPort + 1` 作为 Worker 端口，未申请该端口 | P2，测试稳定性 | 已多次出现偶发监听失败，单独复跑可通过。已请求用户确认改用独立 `AllocateAvailablePort()`；未获确认前保持夹具不变 |
| brpc keytable pool 的既有 LSan 报告 | P2，验证限制 | 阻止完整 sanitizer 绿灯；建议单独评估依赖整体插桩及其生命周期注解，不在本次升级 brpc 或屏蔽报告 |
| aarch64 / TSan / 全依赖插桩 | 未验证 | 本机只验证 x86_64；没有配置 bthread 所需的完整线程检测环境，不作数据竞争检测全通过的声明 |

本次业务核心及依赖边界已收敛为单一生产路径。额外问题仅记录并等待确认，不扩大生产整改范围。
