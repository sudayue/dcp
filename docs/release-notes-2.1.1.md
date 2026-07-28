# DCP 2.1.1 升级说明

## 主要变更

- Model 插件宿主统一为 `dcp_model_host`，运行目录统一为 `plugins/models/`。
- Model 身份由只读 `data/plugin.db` 提供，注册、快照与北向接口统一使用正数 `plugin_id`。
- Worker/Standalone 的 `data/plugin_runtime.db` 只保存实例运行信息，不参与身份解析或实时路由。
- `dcp-model-ctl verify` 可在切换服务前离线校验所有已安装模型。

## 升级步骤

1. 停止旧版本服务，并备份安装目录、旧运行数据库和模型目录。
2. 将旧模型包复制到 `plugins/models/installed/`，不要直接删除旧目录。
3. 安装新版本。若目标 `data/plugin.db` 已存在，安装脚本会保留该数据库，不执行覆盖。
4. 执行 `bin/dcp-plugins verify`；全部模型通过后再启动 Standalone 或 Distributed 服务。
5. 核对 Worker 注册、Master 模型列表和 `plugin_runtime.db`，确认稳定后再清理旧目录。

## 已知限制

- 升级不会把 Git 中新增的基线记录自动合并到已有 `plugin.db`。如需新增或更新模型记录，应先离线审核并通过
  明确的数据库变更流程处理。
- 本版本不提供模型 import、register、uninstall、启停 API，也不负责 ZIP 上传、解压或版本管理。
- plugin_id 以本版本基线为准，与历史 catalog ID 不保证兼容；依赖旧 ID 的调用方必须同步更新。
- Master、Worker、Standalone 与 ModelHost 应同版本发布，不支持跨版本 Proto 混合部署。

## 回滚

停止新版本后恢复已备份的二进制、配置和旧模型目录；旧版本如依赖历史运行数据库，可同时恢复其备份。
新 `data/plugin.db` 应保留以便排障，不要在回滚过程中删除。
