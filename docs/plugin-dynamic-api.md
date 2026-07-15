# 动态插件接入与运行协议

## 插件包

ZIP 模型目录包含：

```text
model/
├── model_info.json
└── lib/
    └── libmodel.so
```

`dcp_model_manager` 读取规范化 JSON，生成 32 hex `plugin_id`，加载动态库并监听 PluginRuntimeService。它不会由 Worker 拉起；部署脚本或进程监督器启动后，通过 `--register_to` 主动注册。

## 启动

```bash
dcp_model_manager \
  --model_dir=/opt/dcp/plugins/model \
  --catalog=/opt/dcp/conf/PROPOGATION.json \
  --rpc=0.0.0.0:9001 \
  --advertise=model-a.plugins.dcp.internal:9001 \
  --register_to=worker-a:8720 \
  --registration_secret='<由部署系统注入>'
```

ModelManager 当前仍使用 gflags 处理模型专用参数；Master、Worker、Standalone 使用唯一 `--config=<path>` 参数。两者不要混淆。

## 注册字段

RegisterModel 上报稳定描述和实例身份：plugin id、version、algorithms、catalog id、model info、instance id、advertised endpoint、metadata digest。成功响应返回 generation、lease token 和 TTL。

Worker 先校验 HMAC 与 endpoint 策略，再反向 Handshake。禁止 endpoint 不会触发反连。注册成功后实时路由立即可用；SQLite 写失败只使展示元数据降级，不中断执行面。

## ABI

新动态库使用 `DcpModelApiV1`，配置：

```json
{
  "calc_func_signature": "dcp_model_api_v1",
  "calc_function_name": "DcpGetModelApiV1",
  "max_concurrency": 1,
  "max_queue_depth": 64,
  "max_payload_bytes": 16777216,
  "max_result_bytes": 33554432
}
```

完整函数表、内存所有权和旧 ABI 迁移见 [model-abi-v1.md](model-abi-v1.md)。

## 生命周期

- 正常运行：插件每 TTL/3 加抖动续租。
- Worker 重启：续租失败后插件执行完整重注册，无需重启插件。
- 插件异常退出：Worker 在租约 TTL 内移除路由。
- 正常退出：插件使用当前 instance/generation/token 条件注销。
- Master 重启：Worker 的周期完整快照重建调度目录。

## 安全与排障

生产环境必须启用非空共享密钥、最小 endpoint 白名单和跨主机 mTLS。查看 brpc `/vars` 中 `dcp_plugin_*` 指标，并按 plugin id、instance id、generation、endpoint 关联日志。详见 [plugin-security.md](plugin-security.md)。
