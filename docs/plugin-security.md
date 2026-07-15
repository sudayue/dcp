# 插件注册与控制面安全

## 安全边界

DCP 对两条南向控制链路执行相同的请求认证：

- Plugin Process → Worker：注册、续租、注销。
- Worker → Master：Worker 注册、注销、算法上报、完整插件快照。

请求携带 Unix 毫秒时间、一次性 nonce 和 HMAC-SHA256。服务端使用恒定时间比较签名，只接受前后五分钟时间窗内且未使用过的 nonce。签名或租约令牌不得写入日志。

`plugin.security.registration_secret` 为空时保留旧部署兼容模式，不强制认证。生产部署必须为 Master、Worker、Standalone 和插件进程配置相同的非空高熵密钥。ModelManager 也可通过 `--registration_secret` 接收该值。

## 插件反连地址策略

Worker 在建立反向 Handshake Channel 前校验 `advertised_endpoint`：

- `127.0.0.1`、`localhost`、`::1` 始终允许。
- `allowed_plugin_endpoint_hosts` 可配置精确主机、IPv4 CIDR 或以点开头的 DNS 后缀。
- 端口必须是 1～65535 的十进制整数。
- 禁止地址不会触发 DNS 查询或反向连接。

容器部署示例：

```yaml
worker:
  allowed_plugin_endpoint_hosts:
    - ".plugins.dcp.internal"
    - "10.42.0.0/16"
plugin:
  security:
    registration_secret: "由部署系统注入的随机密钥"
```

不要配置过宽 CIDR，也不要允许云环境元数据地址。DNS 后缀规则要求主机名在后缀前至少还有一个标签。

## Handshake 身份绑定

Worker 反连后同时核对协议版本、`plugin_id`、`instance_id`、插件版本、算法集合和 `metadata_digest`。任一字段不一致都拒绝注册，不写 SQLite，也不加入实时路由。

旧注册请求缺少实例身份时仅走一个迁移周期的兼容校验；配置非空共享密钥后，未签名旧请求会直接失败。

## TLS/mTLS 部署

HMAC 提供请求身份和完整性，但不加密业务载荷。跨主机生产部署必须在每个进程前放置支持双向 TLS 的传输代理（例如服务网格 sidecar），DCP 进程只监听回环地址，代理负责：

1. 校验对端工作负载证书和服务身份。
2. 将通过认证的连接转发到 DCP 回环端口。
3. 限制仅开放 Master↔Worker、Worker↔Plugin 所需服务。

证书轮换采用“双信任窗口”：先下发同时信任新旧 CA 的 trust bundle，再轮换叶证书，确认所有实例使用新证书后移除旧 CA。HMAC 密钥轮换当前需要滚动重启相关进程，应先完成全部消费者配置，再从服务端启用新值；轮换窗口内不得把空密钥作为过渡值。

## 运维检查

- 启动前确认生产配置中的共享密钥非空且权限为最小可读。
- 监控“鉴权失败”“Handshake 身份不一致”“插件发布地址不在允许范围内”日志计数。
- Worker 与插件主机时钟应同步；偏差超过五分钟会拒绝请求。
- 发生密钥泄漏时同时轮换 Master、Worker 和插件配置，并驱逐现有插件租约。
