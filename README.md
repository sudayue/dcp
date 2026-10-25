# DCP — Distributed Compute Platform

DCP 是基于 brpc 的分布式计算调度平台，同一程序通过配置提供控制和执行能力：

```text
Client -> Platform(control) -> Platform(execution) -> Plugin Process
Client -> Platform(combined) -> Plugin Process
```

combined 在同一进程装配正式控制与执行组件，本地直接派发；算法仍在独立进程。
1.6.1 使用 HTTP v4/RPC；所有公开插件操作由一次同步 POST 返回原始结果正文。
Bellhop 已准备断面接收原物理 JSON，同次响应返回 BTL1 兼容 TL 或 BAC1 完整有效结果。
本轮DCP侧实施和实际验证范围见[实施记录](docs/prepared-field-implementation.md)。

## 进程

| 进程 | 说明 |
|---|---|
| `dcp_platform` | combined/control/execution；HTTP、Job、节点和插件目录、异步转发 |
| `dcp_plugin_model` | `model_info.json + lib/` 模型包与既有两种 ABI |
| `dcp_plugin_acoustic` | calculate，原物理JSON → BTL1二维TL / BAC1完整有效结果 |

正式安装由独立看门狗进程（`dcpctl watchdog run`）管理 Platform 和 Plugin Process，插件主动注册；Platform 不扫描、解压或拉起插件。
systemd 只管理一个 `dcp-watchdog.service`，也支持运行同一个看门狗的 manual 模式。

## 构建

前置条件：Linux、Python 3.10+、CMake 3.16+、Ninja、GCC/G++ 9+、GNU make、Perl 5.10+，
以及完整系统开发工具链。Conan 固定为 2.29.1；默认从仓库内源码包离线恢复依赖，
详见 [.offline-env/README.md](.offline-env/README.md)。

```bash
./scripts/build.sh debug
./scripts/build.sh release
```

Debug/Release 默认只编译业务产物。`run_tests.py` 会按所选测试增量编译所需目标；`--list` 不编译。

主要产物：

```text
build/<mode>/bin/dcp_platform
build/<mode>/bin/dcp_plugin_model
build/<mode>/bin/dcp_plugin_acoustic
```

## 测试

```bash
# 当前构建目录的全部 CTest；复用独占 cgroup v2 委派入口执行真实进程场景
sudo python3 test/scripts/run_cgroup_tests.py --user "$(id -un)" -- \
  python3 scripts/run_tests.py debug

# 模块集合
./scripts/run_tests.py debug --suite platform
./scripts/run_tests.py debug --suite plugin_framework

# 层级集合
./scripts/run_tests.py debug --suite unit
./scripts/run_tests.py debug --suite integration
./scripts/run_tests.py debug --suite system

# suite 取并集，regex 进一步缩小
./scripts/run_tests.py debug --suite platform --suite plugin_framework --regex config

# 仅列出
./scripts/run_tests.py release --suite scripts --list
```

suite 从当前 CTest 标签和统一测试命名动态生成；空匹配会失败，避免静默漏测。

## 本地运行

开发运行复用正式资源启动器。先将 `DCP_CGROUP_ROOT` 设为独占、可写并提供 memory controller 的
cgroup v2 委派目录；Platform 和声学实例分别读取自己的 YAML：

```bash
./scripts/dev/run.sh dcp_platform debug
```

源码只保留 `config/platform/example.platform.yaml`，包含以 `---` 分隔的三个角色配置段。
构建从 combined 段生成 `build/<模式>/generated/config/platform.yaml`，开发入口默认使用该配置。
选择其他角色时可复制对应段到自己的 `platform.yaml`，再作为开发入口的配置参数传入。
安装包和安装树同时保留 `conf/example.platform.yaml` 与默认 `conf/platform.yaml`；
通过 `dcpctl role set` 切换角色会自动更新同一份 `conf/platform.yaml`，不生成其他角色文件。

声学实例由 YAML 指定统一 `endpoint` 和 `platform_endpoint`，身份库固定为 `data/db/plugin.db`，接收已准备断面，
无需环境文件；常驻线程池随实例复用。Model 使用原生参数指定模型包、身份库和资源额度：

```bash
./scripts/dev/run.sh dcp_plugin_acoustic debug /path/to/acoustic-instance.yaml
# Model 参数与 H/M/W 选择见配置参考，再交给同一 run.sh 入口
# ./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml
```

运行配置保留实例 H/M（Model 另有工作额度 W）、部署地址、名称、路径和必要用户选择：Platform 的角色、Model 的开放操作和机器并发上限、
声学求解线程、日志等级与终端输出。心跳、期限、RPC 线程、队列、输入/结果/缓存额度和日志滚动均由代码或模型包合同确定。
调整静态策略应修改所属代码并验证对应行为；配置模板只写运行字段，旧模板删除不再读取的策略项。
加载器只读取支持的运行字段，未知及已移除字段直接忽略；已读取字段仍校验必填、类型和取值范围，见 [配置参考](docs/reference.md#3-配置)。

## 打包与安装

打包机还需安装 `binutils`（提供 `readelf`、`strip`）和 `patchelf`；后者为随包的原生 sqlite3 CLI
设置相对 RPATH，使其使用包内 SQLite 共享库。Ubuntu/Debian 可执行 `sudo apt-get install binutils patchelf`。
离线环境可将匹配打包机架构的 `patchelf` 放入 PATH 或 `build/package-tools/usr/bin/`。

```bash
./scripts/build/package.py release   # 省略模式时也是 release
```

在发布包目录中：

```bash
sudo ./install.sh --prefix /opt
/opt/dcp/bin/dcpctl status
/opt/dcp/bin/dcpctl role show
/opt/dcp/bin/dcpctl plugin list
```

唯一发布包包含 platform、acoustic 和 model。首次安装默认 combined，立即启动并设置开机自启，
运行声学实例 `acoustic`；Model 宿主已安装，实际模型通过 import 导入并配置、启用实例。
`--prefix` 为安装父目录。manual 安装使用 `--service-manager manual --cgroup-root <已委派的绝对目录>`，
不配置系统服务。角色、组件装卸、实例启用与升级规则见
[部署合同](scripts/deploy/README.md)，实施和验收事实见 [实施记录](docs/full-bundle-watchdog-implementation.md)。

## 目录

```text
config/       共享配置模板
cmake/        CMake 模块
conan/        Conan profile 与自建 recipe
docs/         架构、参考、发布说明与整改归档
resources/    plugin.db 当前 Schema 与基线 SQL
scripts/      构建、测试、CI 与部署脚本
src/          contracts、infra、platform、plugins、transport
test/         unit/integration/system 与脚本测试
```

## 文档入口

- [系统架构](docs/architecture.md)
- [开发、配置与接口参考](docs/reference.md)
- [DCP 2.2.0 发布说明](docs/release-notes-2.2.0.md)
- [代码实现整改记录](docs/code-remediation-plan.md)
- [整改归档摘要](docs/remediation/README.md)
- [部署合同](scripts/deploy/README.md)
- [Platform](src/platform/README.md)
- [Plugin](src/plugins/README.md)
