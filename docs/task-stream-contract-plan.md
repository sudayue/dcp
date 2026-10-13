# TaskStream 合同与角色回调调整方案

> **已合并：** 后续实施和进度统一维护于 [DCP_1012 统一实施计划](DCP_1012_统一实施计划.md)。
> 下文保留合并前正文与历史记录；原状态、阶段编号和入口声明仅用于追溯，以统一计划为准。


日期：2026-10-12。状态：讨论方案，尚未实施；下列验证命令和用例为验收计划，未执行。

采用已选定的方向：**显式区分握手前后的合同，由会话持有角色回调及其捕获，直到对应通信尾部结束。**
本次调整 C++ 接口和所有权表达，保持当前线上协议、错误政策、容量限制和算法生命周期行为。

## 1. 将请求合同与回调分开

在 [TaskStream.h](../src/transport/TaskStream.h) 中，用以下三个纯值类型替代 `TaskStreamContext` 的数据字段：

| 类型 | 字段与含义 |
|---|---|
| `TaskStreamRequest` | `requestId`、`inputBytes`、`maxInputBytes`、`maxResultBytes`、`deadline`；表达关联、长度、预算和本地绝对期限 |
| `TaskStreamChildRequest` | `request`、`requestedSelection`、`optional<PayloadEncoding> inputEncoding`；表达尚待选择的子调用，保留请求方已有的发布和输入编码约束 |
| `TaskStreamContract` | `request`、完整 `selection`、`inputEncoding`、`outputEncoding`、`pluginInstanceId`；表达可以开放正文的已绑定合同 |

`inputBytes == nullopt` 继续表示未指定预期长度，`0` 表示明确的空正文。预算默认值沿用当前实现。
已绑定合同在入口校验完整发布、有效编码和实例身份。

会话内部通过 `variant<TaskStreamChildRequest, TaskStreamContract>` 保存合同，绑定成功后替换待选择分支。
握手状态仍由现有会话阶段维护；合同中不加入同步或完成状态。这些类型属于本地流会话接口，继续放在 transport，
复用 contracts 中已有的业务类型。

## 2. 按业务角色提供回调

角色按正文职责划分，独立于 brpc 建流方向：

| 回调组 | 必需回调 | 可选回调 |
|---|---|---|
| `TaskStreamSourceCallbacks`：发送输入、接收结果 | `complete(TaskOutcome)` | `receiveResult`、`classifyFailure`、`resultReceived(TaskReport)`、`closed()` |
| `TaskStreamExecutorCallbacks`：接收输入、执行并回传结果 | `execute(TaskRequest, TaskDone)` | `admitInput`、`resultReady(TaskReport)`、`resultConfirmed()`、`closed()` |
| `TaskRelayCallbacks`：双向中转 | `complete(TaskReport)` | `classifyFailure`、`returned()`、`resultReceived(TaskReport)` |

回调签名沿用现有类型。必需回调缺失时拒绝建立会话；可选回调的缺省行为沿用现有实现。
`handshakeFailure` 单独作为拥有型 `Invoke` 的可选参数，由握手对象持有。

事件含义明确保留：

- `resultReady` 表示执行端准备发送的终态元数据；完整 ACK 前允许传输失败替代该结果。
- `resultReceived` 表示完整接管合法结果或远端失败，本地合成通信失败不触发。
- `resultConfirmed` 表示执行端收到完整接收 ACK。
- `returned` 表示中转观察到合法成功元数据。
- `closed` 表示本端真实流关闭，不证明算法退出。

## 3. 一次绑定合同，明确捕获的释放事件

已绑定入口接收 `TaskStreamContract`；子调用入口接收 `TaskStreamChildRequest`。
各入口只接收自己的角色回调组，`complete` 和 `execute` 不再另行传递。

[TaskInvocationClient](../src/transport/TaskInvocationClient.h) 的子握手改为返回
`variant<TaskStreamContract, TaskReport>`，取消对外部 Context 的回写。
中转 `Dispatch` 携带初始合同、角色回调和 `open(Session&)`，其中 `open` 同样返回已绑定合同或失败。

RPC 适配器取得成功合同后，调用 `Session::BindContract` 一次安装，再确认握手。
绑定核对请求关联、长度、预算和请求方已有约束，期限不得扩大；已有绑定只能精确匹配。
正文开放后拒绝修改合同。中转握手期追加观察者、安装失败政策的能力保留。

回调组按值传入，内部通过稳定的共享快照持有；锁内领取通知权，锁外执行回调和销毁捕获。
通知完成后仍保留回调组，不通过清空函数对象表达一次性完成。

| 所有者 | 捕获保留到哪个事件 |
|---|---|
| 单端会话 | 真实 `on_closed` 尾部；正在执行的回调和发送工作项各自继续持有快照 |
| 拥有型握手 | Controller、消息、Channel 和发起／完成尾部全部结束 |
| 中转会话 | 已建立的两端均实际关闭，且最后一个转发／回调尾部结束 |
| 算法运行时 | 按原有执行租约维持真实执行生命周期，独立于流关闭 |

`WaitDrained` 计数归零前，必须先释放对应快照和借用资源。
即使调用者继续持有已关闭的 `Session`，会话也应释放这些业务捕获。

据此删除 [NodeExecutionRpc.cpp](../src/platform/execution/NodeExecutionRpc.cpp) 中只用于保活的空 `closed` 回调；
任务由源端完成回调组明确保留。

## 4. 实施顺序与验收

分两步完成：先调整合同值及握手返回路径，同步 Platform、Plugin 和辅助测试调用者；
再迁移角色回调、尾部持有与释放逻辑，删除旧 `TaskStreamContext` 路径。
同步更新接口注释、transport README 和现行架构中的对应合同。

在现有集成测试中补充：

- 待选择合同不能开放正文；正确绑定成功，身份、编码、预算不符和正文后的重绑定被拒绝。
- 完成通知发生后，捕获仍存活；最后通信尾部结束后释放，包括调用者仍持有 Session 的情况。
- 流先关闭、握手后完成，以及中转仅一端关闭时，资源保留正确。
- 回调立即取消、抛异常、失败和超时竞争仍只交付一次；迟到算法结果保持安全。
- `WaitDrained` 等待握手、发送和回调捕获释放，相关容量最终归还。

实施后执行改动文件格式检查、`./scripts/build.sh debug`，以及：

```bash
./scripts/run_tests.sh debug \
  --suite transport --suite platform --suite plugin_framework \
  -- --parallel 2
```

实施以当前工作区为基线，保留已有修改；不新增运行时依赖或通用租约接口。
本方案只记录拟实施设计，不作为当前架构或验证通过的证据。
