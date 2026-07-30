# C0 兼容合同冻结（c0-compatibility-contract.md）

> 阶段：C0（v2.1 §2）
> 基线：`2.1.1` @ `a1972d6`
> 性质：当前迭代兼容边界冻结 + 后续下线门禁定义。**本轮不删除任何兼容代码。**
> 原则：代码证据优先。本合同与当前 `src/` 行为一一对应；任何偏离须先改本合同再改代码。

---

## A. 旧 HTTP 请求 envelope — 当前迭代保留，非永久承诺

### C0-01 请求合同

接受旧格式：

```json
{ "id": 7, "input_payload": { "key": "value" } }
```

语义：

```text
id            -> 当前有效 Model plugin_id（不是旧 route 别名）
input_payload -> 归一化为内部 JSON 输入
```

不保证：旧 Model route、旧 plugin_id 推导规则、废弃 ID alias。

**代码证据**：`src/master/Gateway/MasterHttpGateway.cpp` `ParseLegacyCalculateRequest`（:240-300）
- :252 `envelope.find("id")`，缺失则“旧 HTTP 请求缺少 id”
- :258 id 必须是正整数（`<=0` 拒绝，:289）
- :262 `envelope.find("input_payload")`，必须为 JSON object（:264）
- :280 `modelIndex.ResolveModel(pluginId)` → routeKey；`kNotFound`→NOT_FOUND（:281），`kConflict`→CONFLICT（:285）
- 头注释（`MasterHttpGateway.h:5-7`）：“旧同步计算入口的顶层 id 仅在本网关转换为 plugin_id 并解析 route_key”

### C0-02 边界

旧格式只允许存在于：

```text
src/master/Gateway/MasterHttpGateway.*   （R01 改名 HttpGateway）
master HTTP 测试
兼容接口文档
```

禁止进入：`JobManager`、`WorkerRouter`、Worker、Plugin。

**代码证据**：`WorkerRouter::Calculate(routeKey, payloadJson)`（`WorkerRouter.cpp:31`）只接收已归一化的 routeKey+payloadJson，不感知 envelope；`MasterHttpGateway::Calculate` 在 :420-421 完成归一化后才调用 `m_workerRouter->Calculate(routeKey, payloadJson)`。✅ 边界已符合。

### C0-03 当前迭代兼容测试与观测

**测试（已存在，覆盖充分）**：`test/master/integration/MasterHttpServiceTest.cpp`
- :216 `Calculate_LegacyIdRequest` — `{"id":7,"input_payload":{"freq":[100,200]}}` 正常
- :257 `Calculate_LegacyIdValidation` — 缺 input_payload / id=0 / input_payload 非 object / plugin 不可用

**观测（GAP）**：`rg "deprecated|DEPRECATED" src/master` 无结果。当前**无 deprecated 日志或指标**。
- 缺口任务：旧格式请求命中时输出一条 deprecated 日志（或指标计数），用于 C0-04 下线门禁的“旧格式调用量”观测。
- 归属：C0 收尾小代码改动（仅 `MasterHttpGateway.cpp` 一处），不阻塞 P00/R 阶段；可在 R10 HttpGateway 改名时一并加入。

### C0-04 后续下线门禁（本轮不执行删除）

删除旧 envelope 属于后续独立迭代，必须同时满足：

```text
已知外部调用方清单完整
所有调用方完成新格式迁移
旧格式调用有可靠指标（依赖 C0-03 观测补齐）
连续约定窗口内旧格式调用量为 0
发布说明提前公告
新格式系统测试通过
回滚包可用
业务 Owner 和架构负责人明确批准
```

当前整改计划只建立观测和下线条件，**不执行删除**。

---

## B. 旧 Model `plugin_id` / route — 不兼容（硬切换）

### C0-05 切换合同

```text
plugin_id 来自当前 plugin.db 权威记录
route = model/<plugin_id>
```

不实现：旧 route alias、旧 ID 双读、旧 route fallback。

**代码证据**：`src/plugins/ModelHost/ModelHostService.cpp:60` `m_routeKey("model/" + std::to_string(pluginId))`；`RegistrationHelper.cpp:38` 同；提交 `82384d5`“route_key 作为唯一身份键，移除 plugin_id 兼容层”。✅ 已落地。

### C0-06 迁移前置清单

```text
plugin.db 数据迁移
Model 包身份字段核对
内部配置更新
测试数据更新
部署清单更新
所有内部 producer 使用新 route
收集全部外部实际调用的 Model id
逐项确认迁移后 id 仍指向预期 Model
为每个外部 id 核对项记录 Owner 和证据
```

旧 HTTP envelope 无需修改，只要其 `id` 是当前有效 Model plugin_id。

### C0-07 失败和回滚

切换后旧 Model route 返回明确错误。回滚 = 二进制 + plugin.db 备份整体回滚，**不保留双轨代码**。

---

## C. 旧 Host `plugin_id=-1` — 不兼容（硬切换）

### C0-08 拒绝合同

目标版本中以下必须失败：

```text
plugin_id <= 0
Host 无 plugin.db 记录
route != host/<plugin_id>
model_info 为空推断 Host
```

**当前代码（与目标相反，R03-B04 将翻转）**：
- `src/worker/PluginManager/PluginRegService.cpp:96-97`：`if (kHost) return metadata.plugin_id() == -1 && metadata.model_info().empty();` — **当前 -1 + 空 model_info 被接受为合法 Host**
- `src/master/Worker/WorkerDirectory.cpp:379`：同样 `plugin_id() == -1 && model_info().empty()` 判定 Host
- `PluginRegService.cpp:177`：`claim.pluginId = ... plugin_id() : -1` — Host claim 携带 -1

即当前 Host 身份权威是“-1 + 空 model_info”，R03-B04 将改为“正数 plugin_id + route=host/<plugin_id>”。

### C0-09 迁移前置清单

```text
为所有 Host 建立正数 plugin_id
更新 plugin_data.sql
更新 Host 包/配置
更新注册测试（翻转 P00-02 基线预期）
更新部署样例
```

### C0-10 回滚

二进制 + plugin.db 整体回滚，不保留 -1 兼容路径。

### P00-02 Host -1 基线测试（本批补）

新增 `test/worker/unit/PluginRegServiceTest.cpp` 两个 characterization 测试，锁定当前行为，供 R03-B04 翻转预期：

```text
HostNegativeOnePluginIdCurrentlyAcceptedByValidation   当前 -1 通过校验（到达 handshake）
HostPositivePluginIdCurrentlyRejectedByValidation      当前正数 plugin_id 被 Host 校验拒绝
```

R03-B04 实施时，将前者的预期改为 INVALID_ARGUMENT、后者改为通过，即完成翻转。

---

## D. 退出条件

```text
当前迭代 HTTP 兼容边界、测试已冻结（观测缺口已记录为 C0-03 任务）
后续下线门禁已定义，本轮不删除旧格式
所有外部可调用 Model id 迁移核对清单已定义（C0-06）
Model 新身份迁移清单完整（已落地，仅回归）
Host 正数身份迁移清单完整（C0-09，R03-B04 执行）
Host -1 当前行为基线测试已补（P00-02）
```

> 注：C0-03 deprecated 观测为唯一未落地的小代码项，已记录为收尾任务，不阻塞后续。
