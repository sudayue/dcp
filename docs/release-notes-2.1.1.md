# DCP 2.1.1 升级说明

## 主要变更

- Model 插件宿主统一为 `dcp_model_host`，运行目录统一为 `plugins/models/`。
- Model 的 `plugin_id` 由只读 `data/plugin.db` 提供，注册、快照与北向接口统一使用正数 `plugin_id`。
- Worker/Standalone 的 `data/plugin_runtime.db` 只保存 `instance_id` 运行信息，不参与 `plugin_id` 解析或实时路由。
- `dcp-model-ctl verify` 可在切换服务前离线校验所有已安装模型。
- `plugin_info` 主键和 HTTP 模型列表字段统一命名为 `plugin_id`；Proto 字段号保持不变。

## 升级步骤

1. 停止旧版本服务，并备份安装目录、旧运行数据库和模型目录。
2. 将旧模型包复制到 `plugins/models/installed/`，不要直接删除旧目录。
3. 确认现有 `plugin.db` 为 Schema v2，且 `plugin_info` 包含 `plugin_id` 列；更早版本必须先离线迁移到 v2。
4. 使用 `--force` 安装新版本，确保二进制与数据库整套切换。安装脚本会执行版本化迁移
   `migrations/002_to_003.sql`，保留现场 Model 记录，并生成
   `plugin.db.v2.bak`；覆盖文件前会先在一致性副本上完整演练迁移，固定 Host ID 冲突或未知插件类型会在
   现有二进制保持不变时阻止升级。
5. 执行 `bin/dcp-plugins verify`；全部模型通过后再启动 Standalone 或 Distributed 服务。
6. 核对 Worker 注册、Master 模型列表和 `plugin_runtime.db`，确认稳定后再清理旧目录。

## 已知限制

- v2→v3 升级只增加受审 Host 身份，不合并其他新增 Model 基线。如需新增或更新 Model 记录，应先离线审核并
  通过明确的数据库变更流程处理。
- 本版本不提供模型 import、register、uninstall、启停 API，也不负责 ZIP 上传、解压或版本管理。
- `plugin_id` 以本版本基线为准；相关调用方必须同步更新。
- HTTP `GET /api/dcp/v1/models` 返回 `models[].plugin_id`；依赖此前非正式 JSON 字段名的调用方必须同步升级。
- Master、Worker、Standalone 与 ModelHost 应同版本发布，不支持跨版本 Proto 混合部署。

## 回滚

停止新版本后恢复已备份的二进制、配置和旧模型目录；旧版本如依赖历史运行数据库，可同时恢复其备份。
新 `data/plugin.db` 应保留以便排障，不要在回滚过程中删除。
