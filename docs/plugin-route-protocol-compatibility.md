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
