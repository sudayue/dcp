# 插件路由协议兼容矩阵

## 适用版本

本文记录 R1 路由协议迁移。新协议将既有字段纳入 `oneof route_target`：

- `JobRequest.id = 2`、`plugin_id = 3` 的字段号保持不变。
- `PluginExecuteRequest.id = 5`、`plugin_id = 6` 的字段号保持不变。
- `ExecuteJobRequest.plugin_id = 5` 的字段号保持不变，新增 `id = 6`。
- Master 必须先把 catalog `id` 解析为 `plugin_id`，正常分布式链路不向旧 Worker 发送新增的 `id = 6`。

## 滚动升级矩阵

| 发送方 | 接收方 | 路由方式 | 结果 | 约束 |
|---|---|---|---|---|
| 旧 Master | 新 Worker | `plugin_id = 5` | 兼容 | 新 Worker 将字段识别为 `route_target.plugin_id` |
| 新 Master | 旧 Worker | `plugin_id = 5` | 兼容 | Master 必须在发送前解析 catalog `id` |
| 旧 Worker | 新插件运行时 | `id = 5` 后 `plugin_id = 6` | 兼容 | 官方 protobuf 序列化按字段号输出，后出现的 `plugin_id` 成为 oneof 当前值 |
| 新 Worker | 旧插件运行时 | `plugin_id = 6` | 兼容 | 旧运行时仍按原独立字段读取 |
| 新发送方 | 旧 Worker | `id = 6` | 不兼容 | 旧 Worker 会忽略未知字段；生产链路禁止这种组合 |

兼容性测试位于 `PluginRouteProtocolTest.cpp`，验证旧版线数据解析、oneof 唯一性和既有字段号稳定性。

## 兼容路径删除条件

当前兼容路径依赖既有字段号和 Master 侧 catalog 别名解析，不增加第二套路由实现。满足以下条件后，才可在 R8
清理旧版兼容说明和监控：

1. 至少跨越两个次版本发布周期。
2. 所有部署中的 Master、Worker 和插件运行时均已升级到 R1 或更高协议。
3. 连续一个发布周期未观测到旧版双字段 `PluginExecuteRequest`。
4. 协议兼容测试和滚动升级系统测试仍通过。

禁止复用字段 5、6，废弃字段只能使用 protobuf `reserved` 标记。

## 注册认证滚动升级

注册认证新增 `timestamp_ms`、`nonce` 和 `signature`，Worker 上报快照也使用相同的 HMAC-SHA256 信封。
推荐按以下顺序升级，避免新旧节点因密钥配置不一致而互相拒绝：

1. 先发布支持认证字段的新 Master、Worker 和插件进程，但保持共享密钥为空；空密钥仅用于受控迁移窗口。
2. 确认全部实例已升级，并检查认证拒绝指标没有异常增长。
3. 在密钥管理系统中生成独立的插件注册密钥和 Master 控制面密钥，先配置接收方，再配置发送方。
4. 滚动重启后验证错误密钥、过期时间戳和 nonce 重放均被拒绝，随后关闭空密钥兼容窗口。

密钥不是协议版本号的一部分，不得通过日志、命令行历史或插件包分发。生产环境不允许长期使用空密钥。

## 模型 ABI 滚动升级

稳定 ABI 入口为 `DcpGetModelApiV1`，返回带 `abi_version` 和 `struct_size` 的 `DcpModelApiV1`。加载器在过渡期仍可
识别旧版动态符号，但会输出兼容告警。删除旧入口前必须同时满足：

1. 至少跨越两个次版本，且所有已登记插件包均导出 V1 入口。
2. 连续一个发布周期没有旧 ABI 加载告警。
3. V1 ABI 的版本、结构长度、异常边界和资源上限测试持续通过。
4. 发布说明明确旧入口的最终移除版本，并提供插件重编译指引。

ABI 结构只能尾部扩展；新增不兼容语义必须发布新入口和新版本，不能改变 V1 字段含义。
