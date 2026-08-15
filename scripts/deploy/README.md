# DCP 部署合同

## 目录

```text
<PREFIX>/
├── bin/                         # 核心进程、dcpctl、start.sh、stop.sh
├── conf/
│   ├── dcp.yaml                 # 共享进程配置
│   ├── dcp.env                  # DCP_PROCESS_MANAGER
│   └── plugins/
│       ├── models/<name>.yaml   # Model 实例配置
│       └── hosts/<name>.yaml    # Host 实例配置
├── data/
│   ├── plugin.db                # Schema v5 静态身份权威库
│   └── plugin_runtime.db        # Master/Standalone 单向运维投影
├── plugins/
│   ├── models/{bin,installed}   # Model Host runtime 容器
│   ├── hosts/{bin,installed}    # Plugin Host runtime 容器
│   ├── model/[<subtype>/]<id>/  # Model 逻辑包路径
│   └── host/[<subtype>/]<id>/   # Host 逻辑包路径
├── run/                         # manual 模式 PID 文件
├── logs/
└── systemd/
```

`plugin.db` 只有静态身份；当前 Worker、Plugin、PID 和 ready 状态只来自
`plugin_runtime.db`。部署脚本不得把运行状态写回 `plugin.db`。
默认运行投影路径为 `<PREFIX>/data/plugin_runtime.db`；自定义路径时应在
`conf/dcp.env` 中同步设置 `DCP_RUNTIME_DB=<absolute-path>`，供 `dcpctl` 只读查询。

## Plugin 实例配置

```yaml
plugin:
  package_dir: plugins/models/installed/bellhop
  listen_endpoint: 0.0.0.0:8721
  advertise_endpoint: 127.0.0.1:8721
  worker_endpoint: 127.0.0.1:8720
  db_path: data/plugin.db
  protocol_version: 3
```

Shell 只根据类型和实例名定位这份 YAML，并将 `--config=<path>` 原样交给
ModelHost/PluginHost。进程字段、插件名称、版本、`PluginKey`、动态库和 ABI
全部由 C++ 配置、包解析与 `PluginIdentityResolver` 负责；运行期不扫描端口，
也不修改实例配置。

## 进程后端

`conf/dcp.env`：

```bash
DCP_PROCESS_MANAGER=manual
```

可取：

- `manual`：`start.sh/stop.sh` 使用纯数字 PID 文件和 `/proc/<pid>/exe` 精确校验；
- `systemd`：`dcpctl` 调用正式 unit，unit 通过 `--foreground` 直接 exec 二进制。

systemd 是生产 supervisor；脚本没有重启循环和健康探测。

卸载会先停止已加载的 Model/Host systemd 实例，再枚举 typed Plugin PID 文件，
按 Plugin、Worker、Master、Standalone 的顺序精确停服。任何精确停止失败都会中止卸载，
不会继续删除安装目录。

## 常用命令

```bash
dcpctl start standalone
dcpctl start master
dcpctl start worker

dcpctl start plugin model bellhop
dcpctl stop plugin model bellhop
dcpctl plugin verify model bellhop

dcpctl status
dcpctl status plugins
dcpctl status --format=json
```

Model 与 Host 可以使用相同实例名。名称有歧义时必须显式传入 `model|host`。

## 状态三态

- `STOPPED`：没有对应的存活进程；
- `UNKNOWN`：PID 被复用，或者进程存活但 ready/Worker/Plugin 投影不匹配；
- `RUNNING`：进程身份正确，且 RuntimeDb 中的当前运维投影与 PID、endpoint 一致。

日志不参与状态推导。

## plugin.db Schema v5

v5 只有一张 `plugin` 表：

```text
type
subtype
id
name
package_version
enabled
```

主键为 `(type, subtype, id)`，route_key 和逻辑包路径都由完整 PluginKey 派生。迁移只支持明确版本链：

```text
v2 -> v3 -> v4 -> v5
v3 -> v4 -> v5
v4 -> v5
```

手工预检：

```bash
python3 migrate-plugin-db.py \
  --database <PREFIX>/data/plugin.db \
  --migrations <PACKAGE>/migrations \
  --check-only
```

正式迁移在同目录临时副本上完成，校验后原子替换，并保存
`plugin.db.v2.bak`、`plugin.db.v3.bak` 或 `plugin.db.v4.bak`。升级前必须停止所有 DCP 服务。

## 安装和升级

```bash
./install.sh --prefix /opt --mode standalone
./install.sh --prefix /opt --mode distributed

# 已有安装升级
./install.sh --prefix /opt --force
```

升级规则：

1. 先检查服务已停止；
2. 在副本上演练完整迁移；
3. 预检通过后安装程序文件；
4. 实际迁移并保留源版本备份；
5. 已有 `conf/dcp.yaml` 和实例配置不覆盖，新版本写为 `.new`。

新安装直接获得 Schema v5。当前协议迁移窗口内生产数据仍保持 subtype 为空且 id 全局唯一。
`plugin_runtime.db` 不随安装包创建，由
Master/Standalone 启动时生成。
