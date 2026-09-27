# DCP 计算链路异步 RPC 实施方案

**范围：仅处理 HTTP → Master → Worker → Plugin 的计算链路。**

基线：用户上传 `dcp.git.092401.tar`，Git HEAD `c51a49af861477dbe2086af7efa8c067a5670f96`。
核查方式：解包工作树的静态源码检查，并核对 brpc 官方资料及 1.17.0 头文件。项目声明 C++17、brpc 1.17.0、protobuf 3.21.12、cpp-httplib 0.47.0。本次不升级这些依赖。
交付性质：可按提交单元实施的设计与验收方案，不是已经应用的补丁。没有修改生产源码，没有运行项目编译、单元测试或集成测试。

本方案替代此前综合方案中关于本项改造的内容。插件互调、type 注册、Compute/Compose、父子任务、工作流、SDK ABI 变更均不在本次范围。

---

## 1. 目标与范围

### 1.1 目标

```text
客户端
  ├─ 同步计算 HTTP：本次响应返回最终结果
  └─ 异步作业 HTTP：返回 job_id，后续查询
            ↓
Master / HttpGateway（cpp-httplib）
            ↓ 统一异步执行实现
Master → Worker：异步 Calculate RPC
            ↓
Worker → Plugin：异步 Calculate RPC
            ↓
PluginRuntime：有界排队、真实算法执行、完成通知
            ↓
结果经原 RPC 响应返回；不增加结果上报协议
```

运行期间，Master/Worker 不用一个线程从远端请求发出一直等到算法结束。Plugin RPC handler 不再等待执行槽，也不再等待算法结果。实际算法仍需计算线程。

### 1.2 明确不做

- 不增加插件调用插件、服务 type 注册、子 Job、分阶段执行、工作流或消息中间件。
- 不修改既有两级 Calculate 的请求/响应字段，不增加 Cancel、InspectCall、结果上报 RPC。
- 不修改 `IPlugin::Execute()`、`PluginExecutor::Execute()` 与 Model 动态函数 ABI。
- 不机械异步化 Probe、注册、心跳、目录读取、参数转换或普通业务函数。
- 不拆 Compute/Compose，不改变父请求应占在途名额的原则。
- 不新增自动重试、端到端期限协议或跨重启恢复。
- 不为了本次内部完成通知，构建 EventBus、通用 Future 框架、每请求 ExecutionQueue 或多套 CallbackManager。

### 1.3 清理原则

**删除旧同步等待机制及重复状态，而不是删除限流。**

每个保留的状态须回答：它限制什么资源，谁改变它，哪个不变量保护它。容器已有且需要承担所有权时，数量从容器取得；没有必要维护容器时，不为删除一个计数器反而新建注册表。

---

## 2. 基线源码与问题位置

| 文件 | 当前实现 | 本次改动 |
|---|---|---|
| `src/master/Worker/WorkerClient.cpp:119–169` | 栈上 Controller/response，Calculate 最后参数为 nullptr | 真正异步客户端，延续调用状态 |
| `src/worker/Plugin/PluginClient.cpp:143–189` | 同步 Calculate，随后解释结果和错误 | 同上，保留 Probe 同步 |
| `src/master/Job/JobTypes.h:66–72` | JobExecutionPort 同步返回 ExecutionOutcome | 改为完成通知合同 |
| `src/master/Job/JobService.cpp:99–143,288–298` | 两个入口共用同步 Execute；后台函数等待后写 Job 终态 | 共用异步 Dispatch；终态由完成通知提交 |
| `src/master/Job/JobExecutor.*` | 固定 std::thread 池，线程执行 task.execute 直到远端结束 | 有界队列＋异步在途窗口＋短时派发 |
| `src/worker/Task/TaskService.cpp:24–80` | 栈上 Permit 持有到插件返回 | Permit 跟随异步请求而不是栈返回 |
| `src/worker/Plugin/PluginService.cpp` | 同步执行后删除失效实例、映射错误 | 结果处理搬到完成路径，逻辑不变 |
| `src/worker/Task/WorkerExecutionV2Rpc.cpp:74–103` | handler 内直接完成计算；局部 ClosureGuard 回包 | 延迟完成原响应 |
| `src/plugins/Core/PluginRuntimeV2Adapter.cpp:77 起` | 直接调用 Runtime.Calculate | 同上 |
| `src/plugins/Core/PluginRuntime.cpp:34–118` | 一次等执行槽，一次等结果；真实算法在独立线程 | 真实待执行队列＋直接完成通知 |
| `src/plugins/Core/PluginExecutionState.*` | 维护 m_running/m_waiting，没有拥有真正待执行对象 | 将容量事实放到真实队列/执行集合中，删除影子计数 |
| `src/master/Job/JobService.cpp:203–211` | 同步排空超时仅记错，随后继续停止 | 不得在仍被回调引用时允许普通销毁 |
| `src/master/App/MasterApp.cpp:222–264` | 先 Join HTTP，再停止 JobService | 先关闭业务准入，保持完成设施，再排空与销毁 |
| `src/worker/App/WorkerApp.cpp:355 起` | Server/任务/目录有既有停止顺序 | 改成明确的 Close/Drain/Join 依赖顺序 |
| `src/plugins/Core/PluginHostAppBase.cpp:120–144` | RequestStop、Server.Join、WaitStopped、共享执行器隔离 | 保留两类结束的区分，衔接新队列与看门狗 |

另外两处计数异常安全要随改造消除：

1. `JobExecutor.cpp:74–75` 先增加 `m_queuedBytes` 再 `push_back`，而注释承诺反过来；分配失败会产生漂移。新实现必须先成功入队再提交字节变更。
2. Runtime 在取得实际执行槽后、线程启动 try 之前复制输入。新实现须先建立拥有输入的请求，再原子提交容量，或在所有失败路径完整回滚；不能漏释放实际槽。

---

## 3. 必须维持的不变量

### 3.1 完成与所有权

1. 一次计算取得一个最终 ExecutionOutcome；RPC response 和服务端 done 只有一个完成所有者。
2. 发起方法返回不意味着计算完成。所有异步使用的数据必须已经拥有，禁止引用短命的函数栈。
3. 收到完成通知之前，可以没有等待线程，但请求仍在途。
4. 上层完成通知返回并释放其捕获状态之后，才结束该层请求的排空责任。
5. 正常、拒绝、异常、线程启动失败、超时、停止均有收尾路径；不能只记录异常却不完成任务。

### 3.2 容量

- `HTTP 直算在途 <= maxInflightCalculations`，这项限制保护仍阻塞等待的 httplib handler。
- `异步 Job 在途 <= executor.maxInflight`。
- 待派发条数与待派发输入字节有界。
- Worker 仍对所有已接纳未结束的 Task 计数，Permit 不因 handler 返回提前释放。
- Runtime 的实际执行数始终受 maxRunning 限制；排队深度受 maxQueued 限制。
- Runtime 的超时响应、故障状态、RPC 断开都不证明真实算法退出。

### 3.3 执行与生命周期

- 网络发起、完成通知、目录移除通知均不得在持有业务互斥量时执行。
- 不为每次远端调用建立一个线程；不在中间层立即 Join/get/wait。
- 正常算法代码可以保持同步；生命周期 Stop/Drain 的等待也不能因为搜索到 wait 就误删。
- 配置校验和每个跨进程输入边界保留；同一边界已经完成的解析不在内部再次机械重复。

---

## 4. 统一的内部异步合同

在现有 `common/Execution/ExecutionContract.h` 中，于 ExecutionOutcome 完整定义之后追加：

```cpp
using ExecutionDone = std::function<void(ExecutionOutcome)>;
```

新增一个别名，不新增 `CompletionRegistry`、`AsyncResult` 或第二套结果码。

建议签名如下（均是目标接口，不是现有实现）：

```cpp
// JobService：直接计算入口，主要由同步 HTTP 适配使用。
void CalculateAsync(ExecutionCommand command, ExecutionDone done);

// Master → Worker。
void CalculateAsync(WorkerDispatchTarget target, ExecutionCommand command, ExecutionDone done);

// TaskService。
void CalculateAsync(ExecutionCommand command, ExecutionDone done);

// PluginService / PluginClient。
void CalculateAsync(worker::PluginTarget target, std::string payloadJson, ExecutionDone done);

// PluginRuntime。
void CalculateAsync(std::string payloadJson, ExecutionDone done);
```

`JobExecutionPort::calculate` 与 `PluginExecutionPort` 改为对应的 void＋ExecutionDone 合同。所有权跨边界的数据按值接收并移动；局部只读数据仍可借用，不对每层所有参数强加 shared_ptr。

**本次内部完成通知允许早于发起函数返回。** brpc 回调可能与发起尾部并发，本地验证拒绝也允许直接完成。调用方须先建立状态再调用，持锁调用一律禁止。这里没有插件业务回调 SDK，不为“统一推迟一次回调”额外建立通用执行设施。Job 派发的补充调度必须投递，避免内联完成导致递归 Pump。

有效调用必须转交一个非空完成函数；空完成函数属于调用者编程错误。参数/容量/网络等正常失败通过完成结果交付。异步接纳之后禁止再用“抛异常＋稍后回调”双通道报告同一个失败。不可恢复的 OOM 不承诺强行构造成功的错误消息，但已取得的所有权必须能释放。

---

## 5. 两级客户端：只在适配层接触 brpc

### 5.1 单次调用状态

分别在两个客户端 cpp 内定义私有 `RpcCall`，按实际差异各自实现，不急于抽通用 RPC 框架。

```text
RpcCall
  Controller
  对应 Proto response
  固定目标身份
  本次 ChannelEntry 的引用
  ExecutionDone
  必要的客户端共享 Impl 引用
```

Controller/response 使用一个调用对象聚合；无需每个字段一个 shared_ptr。原始请求可在普通 Channel 的 CallMethod 返回后释放；不要误将 response 同样放到栈上。

客户端异步方法流程：

1. 准备目标和通道；失败通过 done 返回现有错误。
2. 完整建立 RpcCall、请求字段、超时和 `max_retry=0`。
3. 将唯一完成权移交给 brpc Closure。
4. 调用 stub.Calculate(..., closure)。
5. 发出后不再读取可能已被完成路径销毁的 RpcCall。

为缓存失效等回调尾部仍可能使用的客户端数据，RpcCall 可持有共享 Impl，而不是裸 `WorkerClient*` / `PluginClient*`。只保留真实跨生命周期的共享所有权，不增加一套与上层准入重复的客户端业务计数。

### 5.2 完成顺序

```text
读取 Controller / response
  → 使用既有错误映射
  → 仅按本次目标与本次 ChannelEntry 条件删除旧缓存
  → 转交领域结果
  → 销毁完成闭包和调用状态
```

保持当前语义：RPC 超时不自动逐出实例；传输失败和实例不匹配仍走现有条件失效逻辑；旧实例的迟到完成不能删除或释放新实例。

不得因为回调已经可用了而新增自动重试、备份请求或“失败就重新派发到另一 Worker”。

### 5.3 什么代码删除

删除两个 Calculate 的同步返回版本及生产调用点；删除局部 response/controller＋nullptr 的计算用法。Probe 和其他控制 RPC 的同步用法保留。不要保留 `Calculate` 内部发 Async 然后 Join 的生产兼容外壳。

---

## 6. Worker/Plugin RPC Adapter：正确转交上游完成责任

handler 只负责边界验证、复制/移动异步所需输入、启动异步处理。其后正常退出。

```text
进入 handler
  → 验证实例身份/就绪状态/请求
  → 构造私有 Reply（response、controller 如需要、done）
  → 从局部 ClosureGuard 转交 done 的所有权
  → 调用 CalculateAsync
  → handler 返回
```

关键顺序：**Reply 已建立、done 已从局部守卫转移之后，才允许下游调用发布完成事件。** 下游可能立即失败，不能等到发起函数的最后一行才 release 仍与回调共同拥有的 done。

Reply 的完成处理：

```text
根据 ExecutionOutcome 填写原 response
  → 执行原 done
  → 不再访问 response/controller
```

字段写入异常仍必须以安全的传输失败或内部失败方式完成原请求；不可漏 done。两处 Adapter 内部各放短小 Reply 实现即可，不增设跨层 ResponseContext/ReplyManager。

没有多重竞争完成源的普通 RPC 转发不再增加一层 atomic<bool> finished。brpc 单调用自身只有一次客户端完成，转发层按唯一所有权衔接即可。只有 Runtime 中真实存在算法结束/超时/Stop 竞争时才设置一次性的结果仲裁。

---

## 7. Master：有界异步派发，不再使用长等待线程池

### 7.1 保留入口差别，复用同一个 Dispatch

```text
同步 HTTP
  → JobService.CalculateAsync
  → 取得直算在途名额
  → Dispatch(command, done)

异步 Job
  → StartJob 创建 Pending
  → 有界 JobExecutor 入队
  → 获得异步在途名额后 MarkRunning
  → Dispatch(command, done)
```

Dispatch 是私有普通启动函数，负责当前校验合同之后的预留和单次执行。两条入口最后复用同一条 WorkerClient 异步路径，不是两套计算实现。

直算名额与异步 Job 窗口代表两个不同入口的既有资源约束，不再额外维护一个重复的“总 RPC 数”。只在指标中按需计算总数。

### 7.2 WorkerReservation 不再依赖函数栈

成功 ReserveWorker 后，将 move-only WorkerReservation 放入本次 `DispatchCall` 私有状态。C++17 的 std::function 不能直接保存只含 move-only 捕获的闭包，使用一个明确拥有 reservation 的共享调用状态即可，不把 WorkerReservation 本身改成无约束可复制对象。

完成通知中先解释结果并处理目录变化，然后提交上层结果，最后归还本次预留；在最后归还/宣布排空后，不再访问会被 App 销毁的服务。

预留只代表 Master 尚未结束的派发，并不是远端实际线程/GPU 的占用证明。本次保留原合同，不增加分布式资源释放确认协议。

### 7.3 JobExecutor 的目标实现

保留文件名和公共用途，替换内部机制：

- 拥有一个有界的真实待派发队列。
- `maxInflight` 限制已开始但完成回调尚未收尾的异步 Job。
- 使用 brpc 现有 ExecutionQueue 运行合并后的短时 Pump；该队列只接收唤醒事件，不承载无界 payload。
- 入队和已有 Job 完成时请求 Pump。`pumpScheduled` 只表示是否已有一个派发唤醒待处理，是有效的事件合并状态，不是线程忙碌计数。
- 不创建固定等待线程，不在 Pump 里等待 RPC。

Task 的 execute 改为接受一次结束通知，例如：

```cpp
using TaskDone = std::function<void()>;
using TaskStart = std::function<void(TaskDone)>;
```

内部的 TaskStart 只由 JobService 装配；先建立失败收尾路径再调用它。捕获异常不得只有日志：启动失败需写入 Job 内部失败，并交还窗口。普通一次性 TaskDone 无需每层额外 done 标记；进入异步后由唯一完成路径调用。

### 7.4 Pump 算法

```text
持锁：
  检查状态、队列和 maxInflight。
  每取出一项，同时从 queuedBytes 扣除并增加 inflight。
  转移 Task 到局部批次。
解锁：
  逐项调用启动函数；不得等待最终结果。
完成回调：
  先完成 Job 终态和其捕获状态清理。
  持锁递减 inflight，唤醒 Drain。
  请求下一次 Pump，不递归执行完整派发链。
```

Pump 单次只发有限的一批，避免快速拒绝造成长时间垄断 bthread。唤醒采用检查队列状态与发布状态同一锁保护；确保“完成发生在 Pump 尾部”不会丢唤醒。

### 7.5 入队、停止与异常安全

`StartJob` 的事务边界仍然是：创建 Pending → 成功入队；入队失败删除 Pending；停机取出的已受理 Pending 由 cancel 路径置失败。输入对象只有一份，启动/取消闭包共享必要元数据，不各复制完整 payload。

队列 push 成功后再增加 queuedBytes；判断 `payloadBytes > limit - used`，不先做可能溢出的加法。队列元素出队时精确结算，不用 `min(used, released)` 掩盖本方预算错误。

Stop 关闭接纳并取消待派发项，已发出项通过正常响应或既有 RPC 超时完成。本次不增加每项取消句柄注册表。

ExecutionQueue 只能在 `inflight==0`、所有已承诺启动/完成处理结束、没有待执行 Pump 之后 stop/join，不能提前停完成所需设施。

### 7.6 默认预算

把旧 `workerThreads=4` 替换为 `maxInflight=4`，默认沿用旧异步并发，避免本次性能结构调整顺带放大内存使用。部署方可再按集群资源调高；此时并发不再意味着相同数量的等待线程。

`maxInflight=4` 是安全迁移默认值，不是新架构只能并发 4 次。

---

## 8. 同步 HTTP：只在适配边界等待一次

`HttpGateway::HandleCalculate` 解析现有协议后调用 JobService.CalculateAsync，通过独立完成状态等待结果。

核心写法：

```cpp
auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
auto result = promise->get_future();

m_jobService.CalculateAsync(std::move(command), [promise](ExecutionOutcome outcome) {
    promise->set_value(std::move(outcome));
});

return BuildHttpResponse(result.get());
```

代码为目标写法示意：实际应复用当前 HTTP 响应函数，不新增泛化的 BuildHttpResponse 框架。

该等待仅允许在同步 HTTP 适配和测试中。回调不捕获 httplib::Response、GatewayHttpResponse 局部引用或 request 引用，不承担 HTTP 写回。

首版不再引入独立 HTTP 业务超时仲裁；继续由现有 Master→Worker RPC 超时产生结果。HTTP 客户端断开也不自动宣称算法取消。这避免新的结果竞争和额外计数。

`maxInflightCalculations` 仍保护同步 handler 数量，默认 16；httplib 工作线程默认 32。不能把二者误认成内部同步 RPC 计数一起删除。

`StartJob`、GetJob、列表、探针保持原来的短请求语义。HTTP 成功/失败状态、字段默认值省略、结果原文、状态枚举映射均不在本次修改。

---

## 9. Worker：Permit 保留，但变为请求所有权

### 9.1 正常路径

```text
TaskService.CalculateAsync
  → TryAcquire
  → 输入边界检查
  → 选择 Plugin
  → 构造持有 Permit 的请求状态
  → PluginService.CalculateAsync
  → 当前函数返回
```

完成方向：

```text
PluginClient 完成
  → PluginService 保持既有错误映射与条件移除
  → TaskService 转交结果
  → 上游 Reply 完成
  → 清理请求闭包，归还 Permit
```

Permit 的 move 构造/赋值必须让原对象失效。所有早期失败与异常通过该对象释放；不能手工 `Release()` 后又由析构重复归还。

### 9.2 不增加重复计数

继续由 `TaskAdmission::m_active` 唯一维护该 Worker 接纳的任务数，同时用于限流、指标与 Stop 排空。PluginService、WorkerExecutionV2Rpc、PluginClient 不再各自增加同含义的 active/pending 数。

Server 自己的协议在途与 TaskAdmission 不同：前者含注册/探测等，后者只计已通过任务准入的计算请求，不能相互替代。

`PluginService` 完成路径保留“传输失败/实例不匹配 → 条件移除实例并映射 Unavailable”“超时保留实例”的现有规则，不在本次重新设计。

---

## 10. PluginRuntime：去掉等待 RPC 的线程，而不是去掉算法线程

### 10.1 真实数据结构

Runtime 持有：

```text
pending：deque，拥有尚未开始的输入和完成通知。
running：执行记录集合，拥有已经启动/占槽的 Run。
state：Running / Faulted / Stopping / Stopped。
limits：maxRunning、maxQueued、输入/结果上限。
```

Run 保存输入、一次完成函数、开始时间/执行截止、执行器生命周期引用等实际需要的字段。为检索运行记录可用内部地址/序号，不新增协议级 callId。

`pending.size()` 是排队数；`running.size()` 是实际占用数。超时但算法未退出的 Run 必须保留在 running 中。

删除 PluginExecutionState 中与这两份容器重复的 m_waiting/m_running；整个影子状态机不再独立保留。limits 与 RuntimeState 移到 `PluginRuntime.h`，输入/结果校验迁入 Runtime.cpp 的私有普通函数。删除不再有独立职责的 PluginExecutionState.h/.cpp，相关策略测试迁为 Runtime 行为测试；不能留下空 core 目标。

### 10.2 准入算法

1. 执行单次输入边界检查，建立拥有输入与回调的请求。
2. 同一把锁内检查 state。
3. 有真实空闲槽：直接登记 running，占槽后在锁外启动算法。
4. 无槽且队列未满：push 到 pending；返回，不等待。
5. 无槽且队列已满：在锁外交付 Unavailable。

`maxQueued=0` 仍表示不允许等待，不表示禁止直接占用空闲执行槽。入队/登记的分配失败必须回滚；不得预先递增影子数量。

### 10.3 算法执行方式

本次可以保留当前“实际算法使用独立 std::thread 并持有共享 Impl”的机制，运行数量严格由 running 集合限制。**这个线程在执行算法，不是 RPC 等待线程，不因本次异步化而判为无效代码。** 不为 Master/Worker 增加同类线程。

本次不强制附带改造成通用线程池。若后续根据性能测量改用固定计算池，不应改变这里的输入、完成和资源合同。

算法真正返回后：

```text
MapResult
  → 在 mutex 下取得尚未被超时/Stop 取走的完成函数
  → 锁外交付结果（若仍有完成权）
  → 清理与本次完成有关的状态
  → 从 running 移除
  → 在同一锁保护下选择后续 pending 并登记 running
  → 锁外启动后续计算
```

迟到结果没有完成权时丢弃结果、清理真实执行状态，不再碰旧 RPC response。

### 10.4 看门狗不能删除

旧 `condition.wait_for(executionTimeout)` 同时承担看门狗职责。删除 handler 等待后，用 **Runtime 级一个共享看门狗** 替代，不为每个 RPC 留一个等待线程。

推荐在 Runtime 内使用一个 monitor 线程与条件变量，等待最近的运行期限；同一个 mutex 保护 running/deadline/state。没有启用执行超时时不需要启动 monitor。该线程只处理短时状态转换和完成通知，不执行算法。

执行超时从取得运行槽、提交算法启动时起计，不把此前 Runtime 排队等待隐式并入执行超时，以免改变已有合同。

超时处理：

- 触发者一次性取得 Timeout 结果；Runtime 进入 Faulted。
- 不启动更多 pending；其他未完成响应按现有故障合同返回 Unavailable。
- 发起现有 PluginShutdown/HostProcessExitGuard 隔离退出。
- running 中仍执行的算法不因此移除；真实退出前不卸载动态库。
- RequestStop 即使在 executionTimeout=0 时也必须完成挂起响应，不能让 Server.Join 永久等待。

结果仲裁优先用“在 mutex 内移动非空完成函数并置空”的唯一所有权，不额外维护 `done bool + resultReady bool + completed atomic` 三份同义状态。所有回调在锁外调用。

### 10.5 Stop 的两种结束

`RequestStop()` 关闭入口、取出 pending/尚未回复的运行项完成权并在锁外完成响应，使 Server.Join 可以结束。

`WaitStopped()` 仍等待实际 running 清空，并 join 看门狗保证其完成处理已经退出。不能只看 RPC 都回复了就卸载执行器。

仍未退出的算法由共享 Impl 保持动态库存活，现有 HostProcessExitGuard 在停止期限保障进程隔离退出。这是实际安全边界，不用大量 RPC 计数替代它。

---

## 11. 计数与无效代码处置清单

### 11.1 删除或替换

| 当前对象/代码 | 处置 | 删除后的职责归属 |
|---|---|---|
| 两级客户端同步 Calculate | 删除生产版本 | CalculateAsync＋RpcCall |
| JobService::Calculate 的同步等待形式 | 删除 | HTTP 边界 wait＋CalculateAsync |
| 旧私有 Execute＋ExecuteAsync 的同步封装组合 | 替换 | 单一异步 Dispatch＋两个结果出口 |
| JobExecutor::m_workers、RunWorker、m_taskCondition | 删除等待线程池实现 | 真实队列＋短时 Pump |
| JobExecutorOptions::workerThreads | 删除旧线程配置 | maxInflight 表达窗口 |
| JobExecutor 的 m_started/m_accepting/m_stopping/m_stopInProgress | 合并，不保留四个同义布尔量 | 一个明确生命周期 enum；另有必要的 Pump 调度标志 |
| JobService 的 m_running 与 m_admissionOpen | 与 lifecycle 同步合并 | 一把锁下的生命周期决定准入和 sweep 退出 |
| 旧 InflightGuard 栈返回即释放的用法 | 删除该用法/简化旧辅助函数 | 请求完成对象持有直算名额 |
| AsyncExecutionState::result/done 与每请求结果等待 | 删除 | 一次完成函数交付结果 |
| Runtime 等执行槽的 condition.wait | 删除请求等待 | pending 容器 |
| Runtime 等结果的 condition.wait/wait_for | 删除请求等待 | 实际算法完成＋共享看门狗 |
| PluginExecutionState::m_waiting/m_running | 删除影子计数及独立影子状态机 | pending.size()/running.size() |
| 同一 Master 请求在 StartJob、内部执行再次解析同份 JSON | 删除内部重复解析 | 保留对应接纳边界的检查 |
| Stop 超时后仍继续销毁依赖的分支 | 删除不安全退出路径 | 完整排空后销毁，或保留对象等待外部进程退出 |
| JobExecutor 回调异常只写日志不结束 Job | 替换 | 对应 Job 失败＋窗口归还 |

合并生命周期要保留 Starting/Closing/Draining 等真实阶段。不能简单删除标志而丢掉并发 Start/Stop 同步，或让 Close 将状态置为 Stopping 后 Stop 错误等待自己。对独立子模块的生命周期也不能因为枚举名字相近就认定重复。

### 11.2 保留且解释用途

| 状态/限制 | 保留原因 |
|---|---|
| JobService 直算在途数（现 m_inflightCalculations） | 同步 HTTP 仍等待，保护其等待请求数量；同时支撑其排空 |
| JobExecutor 新的异步 inflight | 替代原线程数隐含的异步作业窗口，不是等待线程计数 |
| JobExecutor::m_queuedBytes | 防止大输入在队列中耗尽内存；高频预算不要求每次遍历求和 |
| WorkerSlot::active / WorkerReservation | Master 按固定 Worker 实例做原子预留，防止过量派发 |
| TaskAdmission::m_active / Permit | Worker 本地最终准入，与跨进程 Master 估计不同 |
| Runtime maxRunning、maxQueued | 控制真实算法和真实等待输入；数量改从容器读取 |
| JobTable 的结果/错误字节预算 | 异步结果存储仍需上限 |
| JobCount/ChannelCount 等容器派生查询 | 没有重复存储，本身不属于无效计数 |
| 生命周期 Drain 的条件变量、实际算法/看门狗线程 Join | 安全退出需要；不属于业务请求逐跳等待 |
| 目录 heartbeat/projection sequence | 控制平面版本/新鲜度，与异步改造无关 |

**不建立单纯为了删除一个计数器而存在的 map。** Runtime 的 running 集合本就用于拥有真实执行和检查期限，因此可取 size；TaskAdmission 无此需要，一个 m_active 比一张任务注册表更简单。

---

## 12. 错误与期限保持现有语义

| 事件 | 行为 |
|---|---|
| 接纳关闭、窗口满、队列满 | 现有 Unavailable，释放本地已取得资源 |
| 无路由/无可用插件 | 维持现有 NotFound/Unavailable 区分 |
| Worker/Plugin 实例不匹配 | 按本次实例条件失效，不影响替换后的实例 |
| RPC Timeout | 原 timeout 结果；不自动剔除健康实例、不自动重试 |
| 算法失败/抛异常 | 既有 ExecutionFailed 及诊断输出合同 |
| Runtime 看门狗超时 | Runtime Faulted＋现有进程隔离；真实槽仍占用 |
| 排队 Job 被 Stop 取消 | 原 Pending→Failed 路径，不能永远 Pending |
| 响应丢失/断连 | 保持可能已执行的不确定性，不另起新计算 |

本次保留各层当前 timeout 配置，不新增绝对 deadline 报文字段。待派发队列时间、RPC 时间、Runtime 执行时间的统计分别标明，不能把异步化顺带声称为端到端取消或总期限已实现。

本次也不增加主动 RPC Cancel 注册表。正常停机关闭新接纳并依靠现有有限 RPC timeout 排空；插件真实挂死仍使用现有 host 退出保护。未来如单独要求更快取消，再设计独立改动。

---

## 13. 停机顺序与计数归还

### 13.1 Master

```text
JobService.Close：非阻塞关闭全部新计算接纳，关闭 executor 入队/新派发，取消 pending
  → 标记不就绪，HTTP/控制服务器 Stop
  → JobService.Stop：已发 RPC、Job 终态处理和直算完成继续运行，等待安全排空
  → HTTP Join、控制 Server Join
  → WorkerService.Stop，等待最后的目录清扫/通道失效通知
  → 关闭 Job 清扫与短时派发设施（按其依赖安排在 Drain 内）
  → 销毁 JobService/Gateway/RPC Adapter
  → 销毁客户端、目录、Registry、DB
```

HTTP 请求队列中尚未进入业务的请求因 Close 被快速拒绝，不应在停机中继续启动长计算。

`stopDrainTimeout` 若仍保留，改为诊断阈值：到期日志后继续安全等待，不代表可以销毁被引用服务。不得保留“30s 到了，虽然下游 RPC 尚在等待 120s，但先 reset”的行为。本方案不承诺不可靠代码异常下仍在固定时间内完成普通析构。

生命周期 Close 与 Stop 分开：Close 只置关闭态；Stop 的排空拥有者用同一 lifecycle enum 协调。并发 Stop 等已有排空结束，不能互相 join 或持锁等待会用该锁完成的回调。

### 13.2 Worker

```text
Task RPC SetReady(false)，TaskService.Close
  → Server.Stop，阻止新请求
  → TaskService.Stop，保留 PluginService/PluginClient/目录至 Permit 全部归还
  → Server.Join，排空未通过计算准入的 RPC 与控制 handler
  → 停 MasterSession、停止目录过期回调
  → 清 Channel、销毁任务与 RPC 对象
```

Server.Join 不是 TaskService 回调尾部或客户端尾部绝对已经退出的证明，两种职责按顺序闭合。框架回调最后释放请求凭证后不得再访问会被销毁的业务对象；必要的 RPC 缓存尾部由共享 Impl 持有。

### 13.3 Plugin

```text
Server.Stop
  → Runtime.RequestStop（取走并完成 pending 与尚未回复请求的完成权）
  → 停注册/心跳
  → Server.Join（原请求均有回应）
  → Runtime.WaitStopped（实际算法与看门狗退出）
  → 销毁执行器与动态库
```

若真实算法未在停止期限内退出，返回清理未完成的事实，保持共享所有权，进入现有进程退出保护；不提前卸载仍执行的动态库。

---

## 14. 文件与构建目标修改清单

| 位置 | 修改 |
|---|---|
| `src/common/Execution/ExecutionContract.h` | ExecutionDone，其他 wire/领域字段不变 |
| `src/master/Worker/WorkerClient.*` | 异步 Calculate、RpcCall、共享缓存生命周期 |
| `src/master/Job/JobTypes.h` | 异步 JobExecutionPort |
| `src/master/Job/JobService.*` | CalculateAsync、Dispatch、Close/Drain、生命周期与直算凭证 |
| `src/master/Job/JobExecutor.*` | 删除长等待池，真实有界队列＋异步窗口＋Pump |
| `src/master/Job/JobOptions.h` | workerThreads→maxInflight；更新停止阈值语义 |
| `src/master/Http/HttpGateway.cpp` | 同步结果等待仅在本边界，响应转换复用 |
| `src/master/App/MasterApp.cpp` | 端口装配与关闭顺序 |
| `src/master/App/MasterConfig.cpp` | 新配置读取/校验、旧配置明确拒绝 |
| `src/worker/Plugin/PluginTypes.h` | PluginExecutionPort 签名 |
| `src/worker/Plugin/PluginClient.*` | 异步 Calculate，Probe 不变 |
| `src/worker/Plugin/PluginService.*` | 原结果映射迁入完成路径 |
| `src/worker/Task/TaskService.*` | Permit 持有、异步入口与 Close/Drain |
| `src/worker/Task/TaskAdmission.*` | 保留一个计数器与状态，按测试确认精确释放 |
| `src/worker/Task/WorkerExecutionV2Rpc.cpp` | 延迟 Reply，不更改 wire |
| `src/worker/App/WorkerApp.cpp` | 装配、关闭与回滚路径 |
| `src/plugins/Core/PluginRuntime.*` | 真实 pending/running、算法执行通知、共享看门狗 |
| `src/plugins/Core/PluginExecutionState.*` | 删除影子状态类；limits/enum/校验迁移 |
| `src/plugins/Core/PluginRuntimeV2Adapter.cpp` | 延迟 Reply |
| `src/plugins/Core/PluginHostAppBase.cpp` | 停止依赖；不动加载 ABI |
| `src/standalone/App/StandaloneApp.cpp` 与配置 | 复用新装配，禁止保留隐藏同步计算路径 |
| `src/plugins/CMakeLists.txt` | 删已无源码的 dcp_plugin_core，测试和链接迁到 runtime/contract；nlohmann PRIVATE |
| `src/master/CMakeLists.txt` | 仍在现有 runtime 链接 brpc；无需新一级模块 |
| 对应 test CMake、README、reference 文档 | 新合同、配置、测试；旧线程数说明一并删除 |

不增加公共 `AsyncManager`、`CallbackDispatcher`、`RpcContext` 文件。RpcCall/Reply/DispatchCall/Pending/Run 作为对应 cpp 中的私有实现；只有确实需要跨文件共享时才提取。

---

## 15. 配置迁移

建议新配置片段：

```yaml
master:
  http:
    worker_threads: 32
    max_queued_requests: 256
    payload_max_bytes: 16777216

  # 保护仍等待最终结果的同步 HTTP 计算请求。
  max_inflight_calculations: 16
  max_payload_bytes: 16777216

  job_executor:
    # 异步远端计算窗口，不代表任何等待线程数。
    max_inflight: 4
    queue_capacity: 1024
    queue_max_payload_bytes: 268435456

worker:
  max_concurrency: 4

plugin:
  # 保持现有进程层 0=继承包内值的语义。
  max_running: 0
  max_queued: 0
  worker_threads: 4
  shutdown_timeout_ms: 5000
```

`master.job_executor.worker_threads` 失去原有含义，删除读取与配置字段。若输入显式含旧键，配置边界报出迁移到 max_inflight 的错误，不静默忽略、不长期同时维护两个别名。

HTTP 和 plugin 的 worker_threads 是仍有效的服务器线程配置，不能全项目批量删除同名键。

max_inflight 大于 0，队列和字节上限继续校验。文档给出的默认值只用于维持基线峰值，不代替实际部署压测。

---

## 16. 实施提交顺序

每个提交同时修改实现、现有测试和文档，不让生产长期保留两套同步/异步计算路径。

| ID | 内容 | 验收 |
|---|---|---|
| ASYNC-01 | ExecutionDone、可控假异步端口、合同测试 | 单次完成、早完成、错误路径模型确定 |
| ASYNC-02 | 两级客户端 CalculateAsync、缓存/Controller 生命周期 | 真 brpc 快速和延迟响应；自动重试仍关闭 |
| ASYNC-03 | Runtime 真实队列、结果通知、watchdog；Plugin Adapter | handler 不等槽/结果；容量、故障、停止行为等价 |
| ASYNC-04 | Worker Task/PluginService 异步转发和 Permit | handler 返回仍计数；结果与所有失败释放一次 |
| ASYNC-05 | Master Dispatch、JobExecutor、HTTP 边界适配 | 两种 HTTP 共用计算链，异步窗口、队列预算正确 |
| ASYNC-06 | 三层 App/Standalone 启停；删除失效配置/状态/类 | 在途完成后才销毁；无遗漏的同步生产调用 |
| ASYNC-07 | 全量回归、并发/故障注入、删除审计 | 以下测试全部通过、无协议/ABI 偷改 |

短暂用于保持中间提交可编译的测试等待辅助应在 test/support，而不是新增生产同步兼容层。跨模块联动不能在主分支上留下不可构建状态；可将强耦合项合并成一个原子提交。

---

## 17. 验收矩阵

共 39 项验收场景；均为待实施验证，不代表已经运行通过。

### 17.1 RPC 客户端与 Adapter

| ID | 测试 | 预期 |
|---|---|---|
| R01 | 服务端阻塞在测试门闩，调用客户端 Async | 发起调用返回，回调尚未完成 |
| R02 | 远端立即响应、立即失败 | 无栈悬空、无双重完成 |
| R03 | fake port 在发起函数内部完成 | 上层不依赖回调晚于发起返回 |
| R04 | Controller 超时、连接失败、实例不匹配 | 现有码映射和条件缓存失效一致 |
| R05 | 请求字符串在 Async 返回后销毁/修改 | 远端输入仍正确 |
| R06 | 旧实例请求晚到，新实例已注册 | 不删除新通道，不归还新实例预留 |
| R07 | Adapter 下游启动失败或异常 | 原 done 一次，Server.Join 可完成 |
| R08 | 原 handler 已返回但 response 未完成 | 测试服务对象仍存活，响应稍后正确完成 |

### 17.2 Master 与 HTTP

| ID | 测试 | 预期 |
|---|---|---|
| M01 | 同步 HTTP 成功/失败/超时 | 保持既有状态、字段和结果原文 |
| M02 | 提交 /jobs 后远端尚未完成 | 立即受理，查询可见 Pending/Running，最终正确 |
| M03 | 多个慢 Job | 并发受 maxInflight，不受专用等待线程数量限制 |
| M04 | window 满、job 队列满、字节满 | 有界、无多派发、无 Pending 孤儿 |
| M05 | 队列内存分配失败注入 | queuedBytes 不漂移，Job 正确回滚 |
| M06 | 多次快速失败 | 不递归堆栈增长、不丢 Pump 唤醒 |
| M07 | 同步直算达到上限 | 仍快速拒绝，异步提交/探针资源余量保留 |
| M08 | StartJob 与 Close 竞争 | 已受理项成功或失败收尾，未受理项拒绝 |
| M09 | Stop 时有 pending 与 running | pending 失败，running 正常/超时后完成，计数归零 |

### 17.3 Worker 与 Runtime

| ID | 测试 | 预期 |
|---|---|---|
| W01 | handler 已返回但 Plugin 未完成 | ActiveTaskCount 仍为 1 |
| W02 | 参数错、选择失败、网络失败、成功 | 每个已取得 Permit 恰好释放一次 |
| W03 | Task 上限为 1 | 第二请求仍拒绝，不因回调化越限 |
| W04 | Stop 与完成竞争 | 不依赖已销毁 PluginService/Client |
| P01 | maxRunning=1，maxQueued=1 | 第一个执行，第二个入队立即返回，第三个拒绝 |
| P02 | maxQueued=0 | 空槽可执行，满槽不排队 |
| P03 | 线程启动/输入分配失败注入 | 容量和 pending 没有泄漏 |
| P04 | 算法抛异常/超大结果 | 现有映射与上限仍有效 |
| P05 | Runtime 超时，算法继续被门闩阻塞 | Timeout 一次，Faulted，真实 running 仍占用 |
| P06 | 一项超时且有多项运行/排队 | 待响应收敛；不新增执行；峰值不超限 |
| P07 | executionTimeout=0 后 RequestStop | 所有挂起响应仍被完成；实际挂死靠原 host 隔离 |
| P08 | 算法完成与超时竞争 | 只一个最终结果，迟到结果不碰 response |
| P09 | 每请求结束 | running/pending 可归零，不再残留旧影子计数 |

### 17.4 生命周期与系统

| ID | 测试 | 预期 |
|---|---|---|
| L01 | Job 结果提交/失效通道回调中调用 Stop 测试路径 | 无锁内回调死锁；生命周期等待不在本回调自等 |
| L02 | HttpServer.Stop 后有尚未进入 handler 的排队请求 | JobService 已关闭，快速拒绝，不新增长任务 |
| L03 | Runtime wrapper 销毁而算法尚未退出 | 执行器/动态库仍由实际执行所有权保护 |
| L04 | 看门狗正在完成响应时停止 | join 完成设施后才销毁 Adapter/Runtime |
| L05 | Stop 警告阈值小于剩余 RPC 时间 | 不超时后继续 reset 正在被引用的对象 |
| L06 | Master/Worker/Plugin 启动中途失败 | 未启动设施可安全关闭，无遗留回调引用 |
| S01 | Host、Model、Standalone、多 Worker E2E | 既有协议和算法 ABI 正常工作 |
| S02 | 参数配置含被删除的 Job worker_threads | 给出明确迁移错误，不静默取默认 |
| S03 | 连续高并发/重复执行竞态测试 | 无 UAF、双回包、漂移、等待线程线性增长 |

测试尽量使用门闩、promise、barrier 或 fake clock 控制时序，不靠长 sleep 猜测。Runtime 容量测试观测实际执行峰值和接纳行为，不为保存旧白盒 getter 而保留重复计数。

L01 不表示允许完成回调同步调用会等待自己的 Stop：实现应明确定义 Stop 由 App 生命周期线程调用，若违规调用需拒绝/诊断，不能无条件支持自我排空。

---

## 18. 测试文件与实际命令

更新既有测试，而非另建一整套镜像测试目录：

- Master：`JobExecutorTest.cpp`、`JobServiceTest.cpp`、`WorkerClientTest.cpp`、`MasterConfigTest.cpp`、HTTP integration、ExecutionInstance/ExecutionOutcomeFlow。
- Worker：`PluginClientTest.cpp`、`PluginServiceTest.cpp`、`TaskAdmissionTest.cpp`、`TaskServiceTest.cpp`、`WorkerExecutionV2RpcTest.cpp`、WorkerAppLifecycle。
- Plugin：`PluginRuntimeTest.cpp`、`PluginRuntimeV2AdapterTest.cpp`、Host/Model 生命周期测试；将 PluginExecutionStateTest 的有效行为迁入 Runtime 测试。
- Standalone 与 `test/scripts/test_*_e2e.sh` 同步更新。
- `test/scripts/test_target_dependencies.py` 与测试目标元数据中删除失效 core 目标依赖，不绕过依赖边界测试。

在已有依赖可用的开发环境，使用仓库真实入口：

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --suite master --suite worker --suite plugin --suite standalone
./scripts/run_tests.sh debug --suite scripts
./scripts/run_tests.sh debug --suite http-e2e
./scripts/run_tests.sh debug --suite unit -- --repeat until-fail:20
```

另跑 ASan/UBSan 构建；对不涉及 brpc 运行时的状态/队列单测运行 TSan，涉及第三方运行时的诊断先区分库级误报。不能把 sanitizer 未运行写成已通过。

静态检查线索：

```bash
rg -n 'Calculate\([^;]*nullptr|stub.*Calculate|->Calculate\(' src/master src/worker src/plugins
rg -n 'brpc::Join|future.*get|condition\.wait|condition\.wait_for|RunWorker|AsyncExecutionState' src
rg -n 'job_executor\.worker_threads|executor\.workerThreads|PluginExecutionState' src config test docs
```

这些命令用于审查而非简单零命中：允许控制 RPC 同步、HTTP 边界等待、算法/看门狗/lifecycle 的合法等待；禁止生产计算客户端继续同步和中间层等待最终结果。

最终 diff 同时列出“删除的状态/代码”与“保留计数的资源含义”，不能只统计删除行数。

---

## 19. 完成定义

同时满足：

1. 两个客户端的计算请求以真正的 brpc 完成通知返回，所有生产计算调用点已迁移。
2. Worker/Plugin handler 不等待下游计算，服务端完成责任正确延续。
3. 同步 HTTP 只在边界等待；异步 Job 与之共用 Dispatch。
4. 无 Master 专门长等待线程池；无 Runtime 每请求排队/结果等待对象。
5. 有界窗口、Worker Permit、实际算法槽和存储预算仍有效，没有因异步化变成零计数。
6. 容器真值替代重复状态，旧 config、源码、注释、测试和空构建目标一起删除。
7. 终态、超时、Stop、晚到回调、实例替换的生命周期测试通过。
8. 没有混入插件互调、注册协议、容量分类、插件 ABI 或消息中间件改造。

---

## 20. 参考资料

以下资料用于核实库行为，不是 DCP 业务设计的替代：

- brpc Client basics：异步完成、Controller/response 生命周期、早完成、超时与重试。
  https://brpc.apache.org/docs/client/basics/
- brpc Server basics：异步服务 done、Stop 与 Join。
  https://brpc.apache.org/docs/server/basics/
- brpc ExecutionQueue：短时异步串行执行、stop/join；队列本身不替代业务背压。
  https://brpc.apache.org/docs/bthread/execution-queue/
- 与本项目版本一致的 ExecutionQueue/ClosureGuard 头文件。
  https://raw.githubusercontent.com/apache/brpc/1.17.0/src/bthread/execution_queue.h
  https://raw.githubusercontent.com/apache/brpc/1.17.0/src/brpc/closure_guard.h
- 与本项目版本一致的 cpp-httplib 实现，用于核对阻塞 HTTP 与任务队列停机行为。
  https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.47.0/httplib.h

本文涉及 DCP 当前实现的依据为前述归档工作树；测试矩阵与目标类型/接口均为待实施设计，不代表基线已经具有这些能力。
