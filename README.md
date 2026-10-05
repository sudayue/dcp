# DCP — Distributed Compute Platform

DCP 是基于 brpc 的分布式计算调度平台，提供两种正式部署形态：

```text
Client -> Master -> Worker -> Plugin Process      # distributed
Client -> Standalone -> Plugin Process            # standalone
```

Standalone 在同一进程内组合正式 `MasterApp` 与 `WorkerApp`，仍通过 localhost RPC 执行任务，不维护单独的本地执行语义。

## 进程

| 进程 | 说明 |
|---|---|
| `dcp_master` | HTTP、Job 投影、Worker 路由与运行态投影 |
| `dcp_worker` | Plugin 实例、租约与路由、异步任务转发 |
| `dcp_model` | `model_info.json + lib/` 模型包与既有两种 ABI |
| `dcp_acoustic_tl` | 内置声场 TL 插件进程 |
| `dcp_standalone` | 单进程组合正式 Master 与 Worker |

Plugin Process 由部署脚本、systemd 或外部编排系统管理，并主动注册；Worker 不扫描、解压或拉起插件。

## 构建

前置条件：CMake 3.16+、Ninja、GCC/G++ 9+、Conan 2。

```bash
./scripts/build.sh debug
./scripts/build.sh release
```

Debug/Release 默认只编译业务产物。`run_tests.sh` 会按所选测试增量编译所需目标；`--list` 不编译。

主要产物：

```text
build/<mode>/src/platform/master/dcp_master
build/<mode>/src/platform/worker/dcp_worker
build/<mode>/src/platform/standalone/dcp_standalone
build/<mode>/bin/dcp_model
build/<mode>/bin/dcp_acoustic_tl
```

## 测试

```bash
# 当前构建目录的全部 CTest
./scripts/run_tests.sh debug

# 模块集合
./scripts/run_tests.sh debug --suite master
./scripts/run_tests.sh debug --suite worker
./scripts/run_tests.sh debug --suite plugin

# 层级集合
./scripts/run_tests.sh debug --suite unit
./scripts/run_tests.sh debug --suite integration
./scripts/run_tests.sh debug --suite system

# suite 取并集，regex 进一步缩小
./scripts/run_tests.sh debug --suite master --suite worker --regex config

# 仅列出
./scripts/run_tests.sh release --suite scripts --list
```

suite 从当前 CTest 标签和统一测试命名动态生成；空匹配会失败，避免静默漏测。

## 本地运行

所有核心进程只接受一个配置参数：

```bash
./build/debug/src/platform/master/dcp_master --config=config/dcp.yaml
./build/debug/src/platform/worker/dcp_worker --config=config/dcp.yaml
./build/debug/src/platform/standalone/dcp_standalone --config=config/dcp.yaml
```

具体插件由实例 YAML 指定监听、发布地址、Worker 和 `plugin.db`；Model 还指定模型包：

```bash
./build/debug/bin/dcp_model --config=/path/to/model-instance.yaml
./build/debug/bin/dcp_acoustic_tl --config=/path/to/acoustic-instance.yaml
```

## 打包与安装

```bash
./scripts/build/package.sh distributed release
./scripts/build/package.sh standalone release
```

在发布包目录中：

```bash
./install.sh --prefix /opt/dcp
/opt/dcp/bin/dcpctl status
/opt/dcp/bin/dcpctl start standalone
/opt/dcp/bin/dcpctl start plugin model_node01
```

插件启动示例要求另外安装 model 组件、导入外部算法并准备 conf/plugins/model/model_node01.yaml。部署目录、Schema v6、manual/systemd 和升级规则见 [部署合同](scripts/deploy/README.md)。

## 目录

```text
config/       共享配置模板
cmake/        CMake 模块
conan/        Conan profile 与自建 recipe
docs/         架构、参考、发布说明与整改归档
include/dcp/  公开 SDK 头文件
resources/    plugin.db Schema 与迁移 SQL
scripts/      构建、测试、CI 与部署脚本
src/          platform/modules/plugins/sdk
test/         unit/integration/system 与脚本测试
```

## 文档入口

- [系统架构](docs/architecture.md)
- [开发、配置与接口参考](docs/reference.md)
- [DCP 2.2.0 发布说明](docs/release-notes-2.2.0.md)
- [代码实现整改记录](docs/code-remediation-plan.md)
- [整改归档摘要](docs/remediation/README.md)
- [部署合同](scripts/deploy/README.md)
- [Master](src/platform/master/README.md)
- [Worker](src/platform/worker/README.md)
- [Plugin](src/plugins/README.md)
- [Standalone](src/platform/standalone/README.md)
