# DCP Docker 交付

镜像使用正式 platform 组件安装清单。相同 `dcp_platform` 按配置启用 combined/control/execution，
combined 本地直接派发；计算仍在独立的 `dcp_plugin_acoustic` 或 `dcp_plugin_model` 容器中通过 RPC v13 完成。
容器不扫描 ZIP、不拉起子插件，也不创建路由旁路。

## 构建

Conan 版本以 `conan/CONAN_VERSION` 为准。构建、缓存准备、CI 和镜像都登记同一组本地 recipes；源码缓存版本从 VERSION 读取。首次准备缓存需要网络，二进制缓存仅在编译器和配置匹配时命中，不能宣称不同工具链免重编译。

```bash
./docker/scripts/build_base_image.sh
./docker/scripts/build.sh --tag dcp-platform:latest
docker build --build-arg BUILD_BASE=dcp-build-base:20.04-amd64 \
  -f docker/Dockerfile.plugin-base -t dcp-plugin-base:latest .
```

aarch64 使用 `20.04-arm64` 基础镜像标签，在原生对应架构环境构建；不能用 amd64 库交付 arm64。基础缓存归档位于 `.cache/source/`，输入归档不在导出后删除。

构建基础镜像默认归档到 `docker/images/dcp-build-base-20.04-<架构>.tar.gz`。
已有归档时在构建前拒绝执行；再次构建可用 `--output /path/to/new-image.tar.gz` 指定新路径。
导出复用 `package.sh`，失败和竞争创建目标的处理与下述归档入口一致。

## aarch64构建验收

`scripts/build/verify_aarch64.Dockerfile`验证目标必须为linux/arm64，并在镜像内再次核对uname。
默认读取当前VERSION对应的`dcp_source_cache_v<VERSION>_aarch64_release.tgz`及其.sha256；
首次准备允许显式`--build-arg CACHE_ARCH=amd64`只取其他架构的源码缓存，全部目标依赖按armv8构建。
下载源可用PIP_INDEX_URL构建参数指定，默认官方PyPI。

```bash
docker build --platform linux/arm64 -f scripts/build/verify_aarch64.Dockerfile \
  -t dcp-aarch64-verification .
```

x86_64宿主先准备支持arm64的binfmt/QEMU；本轮使用QEMU10.2.3，旧仿真器曾出现编译器随机崩溃。
`arm_sources`阶段可单独构建为诊断环境，在保留容器内完成相同Conan/CMake命令，避免失败丢失编译现场。
最终由check-aarch64-artifacts.py检查三个正式程序和Model测试库，逐个核对aarch64 ELF及全部动态依赖。
独立 HTTP 消费者是 Python 标准库脚本，在同一 ARM 进程环境中以 `-I -S` 执行原 15 场景及网络期限等
六项补充合同；脚本摘要、Python 版本、架构及合同结果与 ELF 证据一起输出到
build/release/verification/aarch64-artifacts.json。Python 脚本不作为 ELF 检查，也无需编译消费者目标。
构建验收不代表ARM实机性能、科学或多机器运行验收。
2026-10-08本轮仿真已按用户要求停止，未完成正式目标验收；保留工具供ARM真实环境执行。

## 配置和身份

平台配置安装于 `/opt/dcp/conf/platform.yaml`；三角色统一样例为 `/opt/dcp/conf/example.platform.yaml`，
源码位于 `config/platform/example.platform.yaml`。构建从 combined 段生成默认配置，Compose 通过
`DCP_PLATFORM_CONFIG` 显式挂载选段保存的 platform.yaml，也可指定本机构建生成的默认配置。
插件实例配置随正式组件安装于 `/opt/dcp/plugins/<组件>/conf/`。示例需复制为实例 YAML，设置稳定的监听/
公告/节点端点、唯一实例名和日志路径；内部容量、心跳、执行及停止期限由代码固定。
Model 可按机器资源设置不超过包发布合同的 `max_running`；
Model 的输入、结果和排队容量遵循包发布合同。路径相对 `/opt/dcp`。host 网络须避免端口重复。

静态身份库由安装器及正式 `dcpctl` 显式检查并登记实际产物；源码准备使用
`scripts/deploy/plugin_registry.py generate` / `register`。不能从 Model 名称或 ZIP 摘要推造 plugin_id。
身份库挂载到 `/opt/dcp/data/db/plugin.db`。Builtin 从镜像内实际程序读取发布描述，Model 包使用
`model_info.json + lib/`；发布按 `plugin_id + version` 登记，不把包摘要作为发布身份。
登记流程见 [接口参考](../docs/reference.md)。

Compose 的两个服务各需一个独占、空的 cgroup v2 委派根，由部署者预先提供 memory controller
及写权限，并通过 `DCP_PLATFORM_CGROUP_ROOT` / `DCP_ACOUSTIC_CGROUP_ROOT` 指定。
Compose 仅将这两个根以相同路径分别挂载到对应容器，不自动授予宿主权限或挂载整个 cgroup 树。

```bash
# 先准备 docker/db/plugin.db 和 docker/instances/acoustic.yaml，再校验配置
# 两个独占空目录须已由部署者委派为可写、带 memory controller 的 cgroup v2 根。
export DCP_PLATFORM_CGROUP_ROOT=/sys/fs/cgroup/dcp-docker/platform
export DCP_ACOUSTIC_CGROUP_ROOT=/sys/fs/cgroup/dcp-docker/acoustic
# 从统一示例选择一个角色，另存后填写其绝对路径。
export DCP_PLATFORM_CONFIG=/absolute/path/platform.yaml
# 此命令只校验 Compose，不启动服务。
docker compose -f docker/docker-compose.platform.yml config --quiet
# 用户部署时显式启动
docker compose -f docker/docker-compose.platform.yml up -d
```

独立插件镜像入口通过 `exec` 转交信号。声学和 Model 均接收实例 YAML，Model 根据其中 model_dir 指定的包匹配预置身份，不接受手工 plugin_id。静态身份库由调用者准备并挂载到安装根的 `data/db/plugin.db`，Model 目录通过 YAML 的 model_dir 选择，endpoint 同时用于监听和登记，须填写可访问的具体地址，不能用 0.0.0.0；platform_endpoint 指向本机 execution/combined。

## 已准备断面求解验证

声学镜像运行 `calculate`，通过一次同步 HTTP v4 POST 提交原物理 JSON，直接接收 BTL1 完整 TL。
插件配置与调用示例见 [已准备断面协议](../docs/prepared-field-protocol.md) 和
[普通 HTTP 消费者](../examples/FastAcoustic/README.md)。

源码进程的 combined、control/execution 和多节点回归使用当前入口：

```bash
./scripts/run_tests.py debug --suite fast_acoustic --regex '^dcp_fast_acoustic_http_.*_test$'
```

上述测试使用本机进程，镜像的发布前验收须针对实际镜像另外执行；当前验证范围见
[实施记录](../docs/prepared-field-implementation.md)。

## Model 包镜像

```bash
./docker/scripts/build-from-zips.sh /path/to/explicit-model-zips --runtime-base dcp-plugin-base:latest
```

每个包在隔离构建上下文验证，只允许一个 `model_info.json + lib/`，拒绝越界路径和符号链接，最多 4096 文件/1 GiB 展开额度。包复制到 `/opt/dcp/models/default`，不会覆盖 `/opt/dcp/plugins/model/bin/dcp_plugin_model`。构建脚本不自动登记、不猜测端口、不替用户选择运行 H/M/W，运行时须通过参数或 DCP_PLUGIN_CONFIG 挂载实例 YAML，也不根据旧源码目录覆盖预编译算法。

## 归档与运维

```bash
./docker/scripts/package.sh dcp-platform:latest /path/to/image.tar.gz
./docker/scripts/install.sh /path/to/image.tar.gz /path/to/compose.yaml
# --start 才启动显式 Compose
./docker/scripts/install.sh /path/to/image.tar.gz /path/to/compose.yaml --start
./docker/scripts/dcp-ctl.sh /path/to/compose.yaml status
```

镜像归档先写目标同目录的本次临时文件，`docker save` 和 gzip 全部成功后才发布最终文件。
失败清理本次临时文件，可直接重试；已有目标（含断开的符号链接）以及竞争创建的目标均拒绝覆盖。

旧 `dcp_plugin_host/dcp_model_host`、旧 Host 的 v2 插件 RPC 和自动扫描 ZIP 的入口已经退出交付范围。镜像构建与注册/计算烟测的实际结果见 docs/verification.md；缺少平台实测时不能由脚本合同推断镜像运行通过。
插件主动登记与目录可见性通过真实 RPC/业务事件观察；不安装或调用已移除的插件探针。
本机进程状态和目录登记分别报告，节点 WorkerProbe 继续用于节点管理。
