# DCP 2.2.0 发布说明

2.2.0 在 2.1.1 架构整改（C00–C09）基础上完成执行协议 v2 收口、北向 HTTP 切换
与插件复合身份启用，并包含一轮全量架构审查的关键修复。

## 主要变更

### 北向 HTTP（R10）

- Master 北向从 brpc HTTP 切换为 cpp-httplib + nlohmann/json，`master_http.proto` 删除，
  北向合同不再依赖 Proto；`HttpGateway` 成为传输无关的纯 JSON 转换层。
- `GET /api/dcp/v1/plugins` 成为唯一插件发现入口，`/algorithms`、`/models` 已删除。
- legacy 同步入口 `/api/dcp/v1/jobs/calculate` 保留兼容。

### 执行链（C09.1）

- 同步执行切换为 v2 预留语义：`ReserveWorker` 容量槽（RAII）+ 最小负载选择 + 同载轮询。
- 异步执行切换为有界执行链（JobExecutor 有界队列 + 固定线程池，队列满快速拒绝）。
- 旧执行协议与状态机删除；v1 元数据链删除。

### Worker 注册与插件身份（C09.1-02/04、R12）

- v2 注册权威化：per-endpoint ticket 会话线性化注册，锁外反探验证。
- 启用 subtype：`plugin.db` 升级为 Schema v5，复合主键 `(type, subtype, plugin_id)`，
  route_key 支持 `type/subtype/<plugin_id>` 三段形式。

### 运维与依赖

- RuntimeDb v3 逻辑投影（best-effort，失败不影响业务）；dcpctl 切换 packaged sqlite3（R11）。
- 离线依赖闭包收口（C09.1-06），Conan 自建 brpc recipe 经 `.offline-env` 可全离线构建。

### 审查修复（2026-08）

- Worker `PluginDirectory` 由五张表简化为单主表 + RR 游标，修复实例移除后
  endpoint 归属记录残留导致异 Key 插件无法复用端口的缺陷。
- 北向 HTTP 线程池显式配置化（`master.http.worker_threads`，默认 32），新增同步计算
  在途上限（`master.max_inflight_calculations`，默认 16，超限快速 503），
  消除少量慢请求占满默认线程池拖垮探针的可用性风险。
- 删除孤儿 `.gitmodules`（submodule 从未注册、指向本地路径）。

## 兼容性说明

- `plugin.db` Schema v4 → v5：升级需执行 `resources/db/migrations/004_to_005.sql`
  （或经 `scripts/build/generate_plugin_db.py` 重建）。
- 北向已删除接口：`GET /api/dcp/v1/algorithms`、`GET /api/dcp/v1/models`（以
  `GET /api/dcp/v1/plugins` 替代）。
- 新增配置键（均有代码默认值，缺省可运行）：`master.http.worker_threads`、
  `master.max_inflight_calculations`。
- 版本号统一以仓库根 `VERSION` 文件为唯一来源（2.2.0），Conan/CMake/打包脚本自动读取。

## 验收

- Debug 构建 + 全量测试 53/53 通过（unit 40 / integration 8 / system 5）。
- clang-format 全量合规，无编译警告。
