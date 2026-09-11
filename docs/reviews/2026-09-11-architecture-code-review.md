# DCP 架构与代码审查报告

审查日期：2026-09-11\
审查基准：`c4f9fae9eed6bfa111a779e719319139d9732bf2`；开始审查时工作区干净。

本轮检查了 Master、Worker、Plugin Runtime、Standalone 的核心链路、CMake 依赖和现有测试，并对照 `AGENTS.md`、`docs/architecture.md`、`docs/reference.md`。以下问题均包含实际代码依据；静态推导与运行复现分别标注。

总体架构的 Master / Worker / Plugin Process 分工、Standalone 复用正式链路方向合理。本轮需要优先处理的风险集中在并发资源隔离、执行实例校验和超时后的真实执行生命周期。

## 架构与约束检查（Standards）

### A1 · P1：计算和控制面共用全局并发限制，健康实例可能被误摘除

**位置：** `src/worker/App/WorkerApp.cpp:170-185`；关联 `src/master/Worker/WorkerClient.cpp:70-79`、`src/master/Job/JobService.cpp:127-132`。

Worker 在同一 brpc Server 上注册 Calculate、PluginHeartbeat、RegisterPlugin 和 WorkerProbe，却把 Server 的全局 `max_concurrency` 直接设为计算容量。本地 Conan brpc 的 `server.h` 和 `baidu_rpc_protocol.cpp` 确认：达限时，所有非内建 RPC 都可能在进入业务处理前收到 ELIMIT。

默认 4 个长计算持续超过插件的 15 秒心跳 TTL，就可能阻断正常插件的心跳并使其被驱逐；而当前计算超时允许到 120 秒。反向竞争也存在：控制 RPC 占用槽位时，Calculate 可能得到 ELIMIT；Master 将其归为传输失败，继而摘除整个健康 Worker。

**修改建议：**使用已有 TaskService 门禁或 Calculate 方法级限制控制业务容量，给注册、心跳、Probe 保留独立接纳能力。将 ELIMIT 映射为暂时不可用，只对有充分依据的连接/实例失效执行摘除。

**验证建议：**真实 Worker 满载时，插件心跳仍持续成功、不会超过 TTL；注入 ELIMIT，断言 Worker 会话仍存在。

**证据状态：**源码与当前依赖实现交叉核实，尚未单独运行满载 TTL 场景。

### A2 · P2：正常插件变化通知被失败退避逻辑吞掉

**位置：** `src/worker/Master/MasterSession.cpp:197`、`:223`、`:236-249`。

正常上报后等待时间设为 heartbeatInterval，但下一轮仍调用只响应停止的 WaitForBackoff。NotifyPluginsChanged 虽然通知条件变量，等待循环会继续睡到原截止时间；能够响应 dirty 的 WaitInterruptibly 未被调用。

因此健康状态下新插件默认可能等待约 5 秒才进入 Master 路由；插件移除后也可能继续被 Master 选择。现有测试使用很短的心跳周期并只检查最终成功，未检验变化驱动上报的时效。

**修改建议：**显式区分“正常等待”和“失败退避”：正常等待允许 dirty 通知提前结束；失败退避保持截止时间，防止重试风暴。

**验证建议：**设置较长心跳周期，在一次成功上报后改变插件集合，断言远早于下次心跳完成上报；同时保留失败退避频率测试。

**证据状态：**静态控制流核实。

### A3 · P3：依赖检查规则与当前目标脱节，PASS 无法证明架构约束成立

**位置：** `scripts/ci/check-target-dependencies.py:8-12`。

规则仍使用已经不存在的 dcp_plugin_core、dcp_model_host_core、dcp_plugin_host_core；未覆盖当前 dcp_plugin_runtime、dcp_model_host、dcp_plugin_host，也未禁止 Master 与 Worker 相互链接实现。

当前源码未发现 Master/Worker 的上述反向链接，因此这是防回归缺口。现有检查脚本本轮运行输出 PASS。

**修改建议：**更新生产目标清单，补齐 Master/Worker 双向禁链以及 Plugin 对两者的反向依赖规则；规则引用不存在的目标时明确失败。把检查接入 CI，并用允许/禁止依赖样例验证检查器；需要验证传递关系时读取 CMake 目标图。

**验证建议：**临时样例加入每一条禁止依赖，脚本必须失败；合法依赖样例通过。

**证据状态：**规则与 CMake 目标核对，已运行原检查器。

## 实现与合同检查（Spec）

### B1 · P1：WorkerClient 缓存淘汰与并发调用之间存在释放后使用窗口

**位置：** `src/master/Worker/WorkerClient.cpp:26-35`、`:54-69`、`:88-91`；缓存所有权见 `WorkerClient.h:48`。

GetChannel 从 unique_ptr 缓存取出裸指针后释放互斥锁。请求 A 拿到该指针、尚未执行 stub.Calculate 时，同 endpoint 的请求 B 可以因传输失败调用 RemoveChannel，销毁唯一持有者。A 随后通过已销毁的 Channel 发起调用，构成释放后使用，可能使 Master 崩溃。

当前锁只保护容器读写，无法保证调用期间对象存活。Worker 侧 PluginClient 已使用 shared_ptr 保持通道存活，可作为本项目内参考。

**修改建议：**缓存和调用方均持有 shared_ptr<ChannelEntry>，使单次调用拥有稳定的通道引用；删除缓存仅影响后续查找。失效处理同时按实例或通道代际匹配，避免旧请求清除新实例通道。

**验证建议：**受控并发交错“取得通道—其他请求淘汰—发起调用”，配合 AddressSanitizer 验证存活性；覆盖旧实例失败与新实例注册交错。

**证据状态：**静态所有权与可达调用链核实；未宣称已复现进程崩溃。

### B2 · P1：看门狗释放仍在执行的槽位，突破串行保证并使线程无界积累

**位置：** `src/plugins/Core/PluginRuntime.cpp:44-54`、`:115-123`。

看门狗超时后旧线程仍可能在同一个 executor 的 Execute 中运行，但 activeCount 已减少，abandonedCount 不参与准入。新请求于是可以并发进入同一执行器；连续挂死会持续增加后台线程及其保留的输入数据。

这与 `src/plugins/IPlugin.h:136` 的“默认串行，只有显式提高 max_concurrency 才要求可重入”相冲突，也无法满足参考手册中容量有界的要求。

**修改建议：**分开建模“调用方等待结束”和“算法执行结束”。旧执行真正结束前仍应计入实际执行容量；对于不能取消的算法，建议首次执行超时后隔离该 Runtime、拒绝后续计算，并交由进程监督器重启。

**验证建议：**实际 Execute 的并发峰值始终不超过 maxRunning；连续超时不能产生无界线程。需同步修正当前“超时即释放并允许再执行”的测试预期。

**证据状态：**现有 PluginRuntimeTest.ExecutionTimeoutFailsFastAndReleasesSlot 已运行，maxRunning=1 时观察到两个尚未返回的 abandoned 执行。

### B3 · P1：执行请求缺少实例校验，端口复用后旧请求会执行新算法

**位置：** `src/worker/Plugin/PluginClient.cpp:83-95`、`src/common/Protocol/WorkerPlugin/plugin_runtime_v2.proto:24-26`、`src/plugins/Core/PluginRuntimeV2Adapter.cpp:57`。

TaskService 虽然固定 PluginTarget，但执行请求仅发送 data，不发送 target.instanceId，接收端也无法核验请求是否发给当前实例。

已复现：先选择 model/acoustic/12 的旧实例，停止旧服务，再让 host/999 复用同一 endpoint 并替换目录记录；随后向旧 target 发出的 Calculate 被新 host/999 执行并成功返回。这会把错误算法的结果作为原请求的成功结果交付。注册 Probe 和目录驱逐隔离不能保护已经选中但尚未发出的请求。

Master → Worker 同样存在协议缺口：WorkerDispatchTarget 保存 workerInstanceId，但 `WorkerClient.cpp:62-64` 只发送 route_key 和 data；该方向未单独运行端口复用复现。

**修改建议：**两级 Calculate 请求均携带 expected_instance_id，由接收端在进入执行器之前校验，不匹配时返回明确失败；Plugin 方向可同时校验预期 PluginKey。仅在发送前再执行一次 Probe 不能消除检查与执行之间的竞争窗口。

**验证建议：**真实端口复用场景下，旧 target 必须失败，替代实例算法的执行次数必须为零。

**证据状态：**Worker → Plugin 使用真实 brpc 服务与端口复用成功复现。

### B4 · P2：超时后缺少队列唤醒，排队请求和宿主停机可能不收敛

**位置：** `src/plugins/Core/PluginRuntime.cpp:48`、`:115-128`；关联 `src/plugins/Core/PluginHostAppBase.cpp:120-128`。

正常完成路径会通知 condition，但超时减少 activeCount 后未通知。maxRunning=1 时，A 挂死、B 已排队；A 的调用超时返回后，B 仍可能无限等待。排队阶段也没有执行超时保护。

宿主停止顺序先 server.Join，再 runtime.Stop；若 Join 等待这些排队 RPC，就无法到达负责唤醒队列的 Runtime 停止操作。

**修改建议：**与 B2 一并建立明确的 Runtime 故障状态，超时隔离时唤醒并拒绝排队请求；停止时先关闭接纳并通知 Runtime，再等待 RPC handler 退出。仅增加 notify 不能解决 B2 的实际执行容量问题。

**验证建议：**长任务挂住且有排队请求时，首任务超时后排队请求须在有限时间内失败；宿主 Stop 也应有界结束。

**证据状态：**临时诊断测试设置 maxRunning=1、maxQueued=1、timeout=100ms，A 超时后再等 300ms，B 仍未执行/返回；释放旧执行器后才继续。停机影响为基于顺序的静态推导。

### B5 · P2：重复启动失败会覆盖仍存活 Master 的运维投影

**位置：** `src/master/Runtime/RuntimeDb.cpp:124-135`；初始化顺序见 `src/master/App/MasterApp.cpp:28-32`。

Master 在绑定端口前初始化 RuntimeDb，而 Initialize 无条件删除数据库及 WAL/SHM。第二个进程使用相同配置启动时，会先破坏第一个进程的投影，再因端口占用失败退出。第一个进程仍运行，但路径上的数据库已经属于失败的新进程。

实测结果：

- 启动前投影：owner_pid=123831，ready=1。
- 第二个进程退出码：1。
- 启动失败后投影：owner_pid=123885，ready=0。
- 第一个进程仍存活，HTTP /status 返回 200。

这样会导致 dcpctl 的进程身份与投影校验失配，无法正确反映运行状态；原进程继续持有的数据库连接也无法自动恢复到新路径上的投影。

**修改建议：**在删除/重建投影前，先取得以数据库路径为粒度、覆盖整个进程生命周期的独占所有权锁。重复实例应在任何投影写入前失败；单纯把初始化移到端口绑定后，不能防止不同端口但共用数据库的配置冲突。

**验证建议：**同配置重复启动失败后，首实例的 owner、ready、Worker 与 Plugin 行均保持不变；不同端口共用数据库也应拒绝第二个 owner。

**证据状态：**使用当前 Debug Master 二进制和隔离临时目录，已复现。

## 验证记录与范围

- `./scripts/build.sh debug`：通过；本轮日志未发现编译 warning。
- `./scripts/run_tests.sh`：55/55 CTest 测试目标通过，耗时 83.78 秒。
- `python3 scripts/ci/check-target-dependencies.py`：PASS，其覆盖缺口见 A3。
- 定向诊断：插件串行限制突破、超时排队不唤醒、端口复用执行错误算法、重复 Master 覆盖投影。
- 本轮未修改生产代码；新增此审查报告。验证以 Debug 为主，没有把静态推导冒充压力测试或 Release 验证。

临时复现材料：

- `/tmp/dcp-review-plugin-iq2qklib/QueueWakeTest.cpp` 和同名二进制。
- `/tmp/dcp-review-plugin-iq2qklib/InstanceFenceTest.cpp` 和同名二进制。
- `/tmp/dcp-review-duplicate-master-n8jag77j/`：两次启动日志、配置、result.json。
- 构建日志：`/tmp/dcp-review-build-20260911.log`。
- 全量测试日志：`/tmp/dcp-review-tests-20260911.log`。

上述两个临时 C++ 测试断言的是“缺陷存在”，运行 PASS 代表成功复现，不代表修复已完成。

Standards 轴共 3 项，最高为 A1/P1；Spec 轴共 5 项，最高为 B1/B2/B3/P1。
