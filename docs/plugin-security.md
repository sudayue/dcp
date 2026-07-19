# 插件注册与控制面部署安全

## 安全边界

DCP 不在应用层提供 Master↔Worker、Worker↔Plugin 控制链路的身份认证。部署前提：

- DCP 各进程运行在可信内网或受控主机环境；
- 网络访问控制由防火墙、容器网络或部署平台负责；
- 跨主机链路的传输安全（加密与对端身份）由部署在 DCP 进程前的 mTLS 代理承担。

控制面仍保留两类非认证性质的一致性校验：

- **插件反连地址策略**：限制 Worker 可反向连接的插件 endpoint，避免误连或 SSRF。
- **Handshake 身份绑定**：确认注册声明与插件进程实际服务能力一致。

租约操作以 `plugin_id + instance_id` 精确匹配当前注册实例。协议不包含 `generation` 或 `lease_token`；这只是
实例一致性校验，不是身份认证。可信边界仍由网络隔离和外部 mTLS 承担。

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
```

不要配置过宽 CIDR，也不要允许云环境元数据地址。DNS 后缀规则要求主机名在后缀前至少还有一个标签。

## Handshake 身份绑定

Worker 反连后同时核对协议版本、`plugin_id`、`instance_id`、插件版本和 `metadata_digest`。任一字段不一致都拒绝注册，不写 SQLite，也不加入实时路由。这是服务身份与版本一致性确认，不等同于身份认证。

## TLS/mTLS 部署

DCP 进程不加密业务载荷。跨主机生产部署必须在每个进程前放置支持双向 TLS 的传输代理（例如服务网格 sidecar），DCP 进程只监听回环地址，代理负责：

1. 校验对端工作负载证书和服务身份。
2. 将通过认证的连接转发到 DCP 回环端口。
3. 限制仅开放 Master↔Worker、Worker↔Plugin 所需服务。

证书轮换采用“双信任窗口”：先下发同时信任新旧 CA 的 trust bundle，再轮换叶证书，确认所有实例使用新证书后移除旧 CA。

## 运维检查

- 为 Worker 配置最小 `allowed_plugin_endpoint_hosts`，不要允许云元数据地址或无边界网段。
- 监控“Handshake 身份不一致”“插件发布地址不在允许范围内”日志计数。
- 跨主机部署确认 mTLS 代理与证书信任链就绪。
