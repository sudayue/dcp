# DCP — Distributed Compute Platform

DCP 是基于 brpc 的分布式计算调度平台，同一程序通过配置提供控制和执行能力：

```text
Client -> Platform(control) -> Platform(execution) -> Plugin Process
Client -> Platform(combined) -> Plugin Process
```

combined 在同一进程装配正式控制与执行组件，本地直接派发；算法仍在独立进程。
4.0使用HTTP v3/RPC v4；Compute/Workflow正式接线与声学完整计算已实现，三组件安装链已验收。
架构收口进度及ARM真实环境待验范围见[实施记录](docs/remediation/platform-4.0-functional.md)。

## 进程

| 进程 | 说明 |
|---|---|
| `dcp_platform` | combined/control/execution；HTTP、Job、节点和插件目录、异步转发 |
| `dcp_model` | `model_info.json + lib/` 模型包与既有两种 ABI |
| `dcp_acoustic` | calculate（Workflow/Public）与solve_section（Compute/Internal），可启用操作子集 |

Plugin Process 由部署脚本、systemd 或外部编排系统管理，并主动注册；Platform 不扫描、解压或拉起插件。

## 构建

前置条件：CMake 3.16+、Ninja、GCC/G++ 9+、Conan 2。

```bash
./scripts/build.sh debug
./scripts/build.sh release
```

Debug/Release 默认只编译业务产物。`run_tests.sh` 会按所选测试增量编译所需目标；`--list` 不编译。

主要产物：

```text
build/<mode>/src/platform/dcp_platform
build/<mode>/bin/dcp_model
build/<mode>/bin/dcp_acoustic
```

## 测试

```bash
# 当前构建目录的全部 CTest
./scripts/run_tests.sh debug

# 模块集合
./scripts/run_tests.sh debug --suite platform
./scripts/run_tests.sh debug --suite platform
./scripts/run_tests.sh debug --suite plugin_framework

# 层级集合
./scripts/run_tests.sh debug --suite unit
./scripts/run_tests.sh debug --suite integration
./scripts/run_tests.sh debug --suite system

# suite 取并集，regex 进一步缩小
./scripts/run_tests.sh debug --suite platform --suite plugin_framework --regex config

# 仅列出
./scripts/run_tests.sh release --suite scripts --list
```

suite 从当前 CTest 标签和统一测试命名动态生成；空匹配会失败，避免静默漏测。

## 本地运行

所有核心进程只接受一个配置参数：

```bash
./build/debug/bin/dcp_platform --config=config/platform.yaml
```

具体插件由实例YAML指定监听、发布地址、`platform_endpoint`和`plugin.db`；Model还指定模型包，
启用calculate的声学实例配置服务器数据集；仅solve_section的实例无需环境文件：

```bash
./build/debug/bin/dcp_model --config=/path/to/model-instance.yaml
./build/debug/bin/dcp_acoustic --config=/path/to/acoustic-instance.yaml
```

## 打包与安装

```bash
./scripts/build/package.sh platform release
./scripts/build/package.sh plugin acoustic release
./scripts/build/package.sh plugin model release
```

在发布包目录中：

```bash
./install.sh --prefix /opt/dcp
/opt/dcp/bin/dcpctl status
/opt/dcp/bin/dcpctl start platform
/opt/dcp/bin/dcpctl start plugin model_node01
```

插件启动示例要求另外安装 model 组件、导入外部算法并准备 conf/plugins/model/model_node01.yaml。部署目录、Schema v6、manual/systemd 和升级规则见 [部署合同](scripts/deploy/README.md)。

## 目录

```text
config/       共享配置模板
cmake/        CMake 模块
conan/        Conan profile 与自建 recipe
docs/         架构、参考、发布说明与整改归档
resources/    plugin.db Schema 与迁移 SQL
scripts/      构建、测试、CI 与部署脚本
src/          platform、plugins、modules、infra；tools 为只读辅助程序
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
