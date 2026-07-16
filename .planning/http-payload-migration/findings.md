# HTTP 插件载荷迁移发现

## 已确认现状
- `PayloadNormalizer` 将 envelope 内 object/array 转成 string，再由 json2pb 第二次解析。
- `MasterHttpGateway::Calculate` 与 `SubmitJob` 都依赖该流程。
- `ServiceOptions.allow_http_body_to_pb` 已关闭，原始 body 位于 request attachment。
- brpc restful mapping 支持路径中间单个 `*`，匹配内容由 `unresolved_path()` 提供。
- Master→Worker→Plugin 已使用 `payload_json` string 直接复制，不需要协议变更。
- `JobManager` 仅拒绝空字符串；空对象文本 `{}` 已是非空载荷。

## 测试 seam
- 通过 `MasterHttpGateway` 的公开 HTTP 方法观察输入解析和响应行为。
- 不直接暴露或测试 Gateway 私有解析帮助函数。
- RPC 调用作为兼容性 seam，确保现有 protobuf 请求行为不变。

## 用户已有修改
- `AGENTS.md`、`config/PROPOGATION.json` 已修改。
- `config/model_info.json`、`docs/0716-review-01.md`、`docs/0716-review-02.md` 未跟踪。
- 本任务不得覆盖或提交这些文件。

## 实现细节
- 新旧 HTTP 路由可映射到同一个 protobuf 方法；新 wildcard 路由通过 `unresolved_path()` 提取 plugin_id。
- `MasterApp::Start` 支持注入 `JobExecutor`，集成测试可在公开 HTTP seam 捕获最终 `PluginExecuteRequest`，验证原始 body 和路由值。
- 旧 HTTP 测试当前以转义 string 构造 `input_payload`；按新契约需要迁移为 object，同时补充 string 被拒绝的用例。
