# DCP — Distributed Compute Platform

DCP 是基于 brpc 的分布式计算调度平台，同一程序通过配置提供控制和执行能力：

```text
Client -> Platform(control) -> Platform(execution) -> Plugin Process
Client -> Platform(combined) -> Plugin Process
```

combined 在同一进程装配正式控制与执行组件，本地直接派发；算法仍在独立进程。
北向使用 HTTP v4，内部使用 RPC。公开计算入口以一次同步 POST 返回原始结果正文。
Bellhop 已准备断面接收原物理 JSON，同次响应返回 `application/cbor`（`acoustic_cbor_v1`）。
默认返回主要结果，附带结果通过 `ResultParts` 选择。
声学输入与结果见[协议说明](plugins/acoustic/docs/prepared-field-protocol.md)，实际验证范围见[验证指南](docs/verification.md)。

## 进程

| 进程 | 说明 |
|---|---|
| `dcp_platform` | combined/control/execution；HTTP、Job、节点和插件目录、异步转发 |
| `dcp_plugin_host` | 每实例加载一个运行包。Acoustic 返回 CBOR 声学结果，Model 适配两种外部算法 ABI。 |

正式安装由独立看门狗进程（`dcpctl watchdog run`）管理 Platform 和 Plugin Process，插件主动注册；Platform 不扫描、解压或拉起插件。
systemd 只管理一个 `dcp-watchdog.service`，也支持运行同一个看门狗的 manual 模式。

## 构建

前置条件：Linux、Python 3.10+、CMake 3.16+、Ninja、GCC/G++ 13+、GNU make、Perl 5.10+，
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
build/<mode>/bin/dcp_plugin_host
build/<mode>/abi-packages/{acoustic,model}/
```

## 测试

```bash
# 当前构建目录的全部 CTest，正式进程场景无需 root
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

开发运行复用独立 POSIX 会话启动器；Platform 和声学实例分别读取自己的 YAML，无需额外内核配置：

```bash
./scripts/dev/run.sh dcp_platform debug
```

源码只保留 `config/platform/example.platform.yaml`，包含以 `---` 分隔的三个角色配置段。
构建从 combined 段生成 `build/<模式>/generated/config/platform.yaml`，开发入口默认使用该配置。
选择其他角色时可复制对应段到自己的 `platform.yaml`，再作为开发入口的配置参数传入。
安装包和安装树同时保留 `conf/example.platform.yaml` 与默认 `conf/platform.yaml`；
通过 `dcpctl role set` 切换角色会自动更新同一份 `conf/platform.yaml`，不生成其他角色文件。

声学实例由 YAML 指定统一 `endpoint` 和 `platform_endpoint`，身份库固定为 `data/db/plugin.db`，接收已准备断面，
无需环境文件，常驻线程池随实例复用。Model 通过实例 YAML 的 `plugin_config.model_dir` 选择外部算法包。

```bash
./scripts/dev/run.sh dcp_plugin_host debug /path/to/acoustic.yaml --package=/path/to/abi-packages/acoustic
./scripts/dev/run.sh dcp_plugin_host debug /path/to/model.yaml --package=/path/to/abi-packages/model
```

运行配置保留部署地址、名称、路径和必要用户选择：Platform 的角色、Model 的开放操作和机器并发上限、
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
/opt/dcp/bin/dcpctl role show
sudo /opt/dcp/bin/dcpctl start
sudo /opt/dcp/bin/dcpctl autostart enable
/opt/dcp/bin/dcpctl status
/opt/dcp/bin/dcpctl plugin list
```

唯一发布包包含 platform、acoustic 和 model。首次安装默认 combined，安装完成后显式配置、启动并开启自启；
声学默认实例名为 `acoustic`，Model 的实际模型通过 import 导入并配置、启用实例。
`--prefix` 为安装父目录。manual 安装使用 `--service-manager manual`，
不配置系统服务。角色、组件装卸、实例启用与升级规则见
[部署合同](scripts/deploy/README.md)，验收摘要及未覆盖范围见 [验证指南](docs/verification.md)。

## 目录

```text
config/       共享配置模板
cmake/        CMake 模块
conan/        Conan profile 与自建 recipe
docs/         架构、参考、协议、验证标准与当前待办
resources/    plugin.db 当前 Schema 与基线 SQL
scripts/      构建、测试、CI 与部署脚本
src/          contracts、infra、platform、plugins、transport
test/         unit/integration/system 与脚本测试
```

## 文档入口

- [系统架构](docs/architecture.md)
- [项目设计与代码实现](docs/design-and-implementation.md)
- [开发、配置与接口参考](docs/reference.md)
- [声学输入与结果协议](plugins/acoustic/docs/prepared-field-protocol.md)
- [验证指南](docs/verification.md)
- [代码可理解性标准](docs/readability.md)
- [当前待办](docs/work-items.md)
- [部署合同](scripts/deploy/README.md)
- [Platform](src/platform/README.md)
- [Plugin](src/plugins/README.md)

## 独立插件与 SDK

具体插件分别由独立仓库维护，公共框架仍在 DCP，SDK 维护入口为 [sdk/](sdk/README.md)。默认 `./scripts/build.sh release` 只构建核心；
整套构建先初始化所需 submodule，再执行 `./scripts/build.sh release --plugins acoustic,model`。
现有全量包仍要求两个插件均被显式选择。SDK 与独立插件开发见 [插件开发](docs/plugin-development.md)。
