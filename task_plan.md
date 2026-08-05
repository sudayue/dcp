# DCP V1.2.1 完整改改执行计划

## 目标

执行 `docs/DCP最新代码完整整改方案_080202.md`，依次完成 C00～C09，修复生产代码、测试、配置、部署和文档，并提交到当前分支。

## 方案编制阶段

| 阶段 | 状态 | 产出 |
|---|---|---|
| 1. 固化基线与审查结论 | complete | 当前 HEAD、门禁、构建测试及报告准确性结论 |
| 2. 建立问题—合同—代码—测试映射 | complete | 完整问题矩阵、优先级和依赖关系 |
| 3. 编写正式整改方案 | complete | `docs/DCP最新代码完整整改方案_080202.md` |
| 4. 自审与交付 | complete | 覆盖性检查、文件链接和交付摘要 |

## 整改执行阶段

| 阶段 | 状态 | 目标 |
|---|---|---|
| C00 | completed | 建立 V1.2.1 纠正包、新基线和版本化机器门禁 |
| C01 | completed | PluginRuntime 停止、Permit、容量和失败语义 |
| C02 | completed | Worker Plugin/Task 幂等、异常和停止语义 |
| C03 | completed | MasterSession 事件 flush 与停机闭环 |
| C04 | completed | 修复审查发现的 Job 对账、生命周期、状态映射、快照边界与验收缺口 |
| C05 | completed | RuntimeDb 单向运维投影、ready 生命周期及失败隔离已验收 |
| C06 | completed | App、共享 Plugin 配置、固定 endpoint 与 Standalone 正式 RPC 已验收 |
| C07 | completed | Schema v4、迁移链、可信状态、manual/systemd 编排和安装升级合同已验收 |
| C08 | in-progress | 执行 C08-01～04：Plugin/Runtime、生命周期、构建测试与文档工程收尾 |
| C09 | pending | 纯验收、稳定性、E2E、安装升级和发布 |


## C07 执行切片

| 切片 | 状态 | 结果 |
|---|---|---|
| C07-01 Schema v4 | complete | `plugin` 单表五字段，固定 `plugin_id` 与唯一静态身份 |
| C07-02 迁移链 | complete | v2→v3→v4 / v3→v4；副本演练、冲突回滚、备份、原子替换 |
| C07-03 Resolver 与测试传播 | complete | Resolver 与两类 Host verify 精确读取 v4；全部直接建库测试迁移到 v4 |
| C07-04 dcpctl 状态 | complete | 进程身份 + RuntimeDb 一次快照聚合，输出 RUNNING/STOPPED/UNKNOWN |
| C07-05 manual/systemd | complete | 明确进程后端；五类 unit 统一限流/重启合同；无双重 supervisor |
| C07-06 安装与打包 | complete | 两类 Host、双迁移资产、`conf/plugins`、配置保留和停机预检 |
| C07-07 阶段门禁 | complete | Debug/Release 各 49/49，Scope 39/39、Tree 453/453、目标依赖检查通过 |

### C07 固定不变式

1. `plugin.db` 只保存静态身份；`plugin_runtime.db` 继续作为 C05 已验收的单向运维投影。
2. v4 迁移前后的既有 `(plugin_id, type, name, version, enabled)` 必须逐条保持。
3. 迁移失败不得修改源库，也不得产生伪成功备份。
4. `dcpctl` 不能仅凭 PID 声称 RUNNING；ready、Worker 和 Plugin 必须与 RuntimeDb 投影一致。
5. Shell 只定位实例 YAML 并传 `--config`；不解析进程字段、插件包、动态库和静态身份，不扫描端口，不实现重启循环。
6. manual 使用精确 PID；systemd 使用 MainPID；`--foreground` 直接 exec，禁止递归回 systemctl。
7. 升级不得覆盖已有用户配置；新配置写入 `.new`。

## C08 执行切片

| 切片 | 状态 | 目标 |
|---|---|---|
| C08-01 | implementation-complete | 租约失效完整事务、Channel 精确删除、PluginRuntime 共享准入与终态预算、Task 结果保留合同 |
| C08-02 | implementation-complete | Master/ModelHost/PluginHost/RegistrationSession 生命周期串行化与公共 Endpoint 解析 |
| C08-03 | implementation-complete | target 级告警、目标架构、CTest 标签和动态 suite/XML |
| C08-04 | implementation-complete | Resolver/Main 边界、活跃文档与局部方法职责收口 |
| C08 本地验收 | pending-local | Debug/Release 构建、全量测试、Scope、Tree 与依赖检查由用户执行 |

### C08 执行边界

- 完整补丁直接应用于 `151a2bfdd3ba291229b3d4c4548f5d81a4fee6d5`。
- 不引入新的业务模块、通用生命周期框架或结果仓库。
- 不提前填写 Debug、Release、Scope、Tree 的通过结果。

## 约束

- V1.2 文档是唯一整改依据，不以报告中的 V1.1 表述覆盖 V1.2。
- 正确性优先于架构收敛，架构收敛优先于文档和验收收尾。
- 每个实施阶段都必须包含测试、Debug/Release 构建、全量测试、Scope/Tree 门禁和中文原子提交。
- 不覆盖 `docs/remediation/v1.2/plan.md` 或伪造既有阶段验收记录。
- 测试 seam 固定为正式方案列出的公共接口/RPC/App/CLI，不测试私有实现。
- 每个行为按 red→green 小切片实现；阶段末按规范做双轴代码审查。

## 已知风险

- 当前 F12 Scope/Tree 失败，不能在原 F12 Start HEAD 上直接追加整改并继续声称 ACCEPTED。
- C00 必须先建立 V1.2.1 纠正执行包、新 Start HEAD、白名单和目录快照。
- 现有 Scope/Tree checker 固定 Fxx/v1.2，需版本化而不能覆盖历史证据。
- 当前有五个未跟踪文档/规划文件，均在 C00 明确归属；不得误收其他用户文件。

## 错误记录

| 错误 | 次数 | 处理 |
|---|---:|---|
| 无 | 0 | - |
| C06 方案写明先 Worker 后 Master，与 Worker 同步注册依赖冲突 | 1 | 实现按 Master 控制面先监听、Worker 再注册，整体失败逆序回滚 |
| C06 V2 将 PluginProcessConfig 伪装为 header-only 并遗漏真实构建依赖 | 1 | V3 恢复声明/实现分离，将实现编入既有 dcp_plugin_runtime，并补正 CMake 与阶段白名单 |
| C06 Standalone 测试仍按旧 RuntimeDb key/value Schema 查询 | 1 | 改为查询单例行 ready 列，消除两个假失败及 E2E 固定 5 秒空等 |
| C07 旧设计要求删除 RuntimeDb，与 C05 已验收合同冲突 | 1 | 保留 RuntimeDb，只做 v4 静态库与只读状态消费 |
| C07 白名单遗漏四个直接构造 v3 的 App/CLI 测试 | 1 | 最小补录测试与白名单自身，未扩大生产范围 |
| C07 stop 仅用 kill -0 将 zombie 误判存活 | 1 | start/stop/status 统一把 /proc 状态 Z 判为已退出 |
| C07 ModelHost verify 仍查询 v3 plugin_info/model_info | 1 | verify 改为 Resolver + Executor，数据库只校验静态身份 |
| C07 Host 打包误用 build/bin/dcp_plugin_host | 1 | 统一使用真实输出 build/plugin_host/dcp_plugin_host |
| C07 核心与 Plugin systemd 重启合同不一致 | 1 | 五类 unit 统一 StartLimit 与 Restart=on-failure |
| C07 V1 dcpctl 在 `set -u` 下同声明引用 `service` | 1 | V2 分步初始化局部变量并增加 nounset 回归断言 |
| C07 V1 假二进制写入字面量 `\n` 污染参数断言 | 1 | V2 修正 C 字符串并覆盖核心与 Plugin 精确 `--config` 参数 |
| C07 V1 `--require-current` 先报表结构而非版本 | 1 | V2 先校验 `PRAGMA user_version`，再校验 v4 结构与约束 |
| C07 V1 遗留术语扫描误扫构建器和测试夹具 | 1 | V2 将扫描边界收窄到生产运行时与配置 |
| C07 V1 卸载无参数调用 `stop.sh` 且忽略失败 | 1 | V2 枚举 typed PID/systemd 实例，停服失败即保留安装目录 |
| C00 Tree 中文路径被 Git 引号编码 | 1 | 生成器的基线读取增加 `core.quotePath=false` 后重建快照 |
| C00 Release Master E2E 端口自碰撞 | 1 | PortUtils 进程内去重，重新构建并执行 Release 全量测试 |
| C00 Scope 暂存中文路径被转义 | 1 | 增加 staged Unicode 测试，Scope diff 禁用 quotePath |

## 交付结论

- 正式方案已生成并完成自审。
- 方案覆盖原报告全部 21 项问题、补充发现的 9 项关键问题和 C00～C09 全部纠正/验收阶段。
- Markdown 代码围栏成对，新增文件无尾随空格。
- 方案编制轮次只修改了文档和规划文件；当前轮次已获授权执行生产整改。
