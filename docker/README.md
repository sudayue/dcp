# DCP Docker 交付

镜像使用正式 platform 组件安装清单。相同 `dcp_platform` 按配置启用 combined/control/execution，
combined 本地直接派发；计算仍在独立的 `dcp_acoustic` 或 `dcp_model` 容器中通过 RPC v10 完成。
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
最终由check-aarch64-artifacts.py检查三个正式程序、协议消费者、环境夹具和Model测试库，
逐个核对aarch64 ELF及全部动态依赖，输出build/release/verification/aarch64-artifacts.json。
构建验收不代表ARM实机性能、科学或多机器运行验收。
2026-10-08本轮仿真已按用户要求停止，未完成正式目标验收；保留工具供ARM真实环境执行。

## 配置和身份

平台配置安装于 `/opt/dcp/conf/platform.yaml`；三角色样例位于 `conf/examples/platform/`。
插件实例配置安装于 `/opt/dcp/conf/plugins/<组件>/`。示例需复制为实例 YAML，设置稳定的监听/
公告/节点端点、唯一实例名、日志和停止期限。路径相对 `/opt/dcp`。host 网络须避免端口重复。

静态身份库必须由正式 `dcpctl`/`tools/register-plugin.py` 入口显式初始化、检查并登记实际产物；不能从 Model 名称或 ZIP 摘要推造 plugin_id。身份库挂载到 `/opt/dcp/db/plugin.db`。Builtin 摘要绑定镜像内实际程序，Model 包使用 `model_info.json + lib/`，按实际包摘要登记。登记流程见 [接口参考](../docs/reference.md)。

```bash
# 先准备 docker/db/plugin.db 和 docker/instances/acoustic.yaml，再校验配置
# 此命令只校验 Compose，不启动服务。
docker compose -f docker/docker-compose.platform.yml config --quiet
# 用户部署时显式启动
docker compose -f docker/docker-compose.platform.yml up -d
```

独立插件镜像入口仅接收 `dcp_model|dcp_acoustic` 和实例 YAML，通过 `exec` 转交信号。没有实例配置时明确失败。静态身份库与 Model 目录由调用者准备和挂载。

## 完整声学镜像验收

同一test_calculation_http.py可消费源码进程或正式镜像；两个镜像参数须成对显式提供。
容器使用隔离临时配置/身份库、当前用户和只读环境数据挂载，测试只管理自己生成的容器名。

```bash
python3 test/plugins/acoustic/system/test_calculation_http.py \
  --platform build/debug/bin/dcp_platform --plugin build/debug/bin/dcp_acoustic \
  --fixture build/debug/test/modules/environment/dcp_environment_fixture_tool \
  --consumer build/debug/test/modules/acoustic/dcp_acoustic_result_consumer --topology remote \
  --platform-image dcp-remediation:consolidation-platform --plugin-image dcp-remediation:consolidation-plugin
```

三个topology为same_instance、separate_operations和remote。2026-10-08的整改业务快照
实际构建两个正式Dockerfile，并通过三拓扑Single/ACT/MIX、真实回执、135109字节结果、
非法源失败、Internal根拒绝及全部SIGTERM退出0。镜像摘要、插件实际摘要和命令见
build/verification/consolidation/docker-*.log；镜像未发布，容器为本机隔离测试。
以上是历史运行证据，不能替代当前 RPC v10 源码快照的镜像、三拓扑和停止验收。

## Model 包镜像

```bash
./docker/scripts/build-from-zips.sh /path/to/explicit-model-zips --runtime-base dcp-plugin-base:latest
```

每个包在隔离构建上下文验证，只允许一个 `model_info.json + lib/`，拒绝越界路径和符号链接，最多 4096 文件/1 GiB 展开额度。包复制到 `/opt/dcp/models/default`，不会覆盖 `/opt/dcp/plugins/model/bin/dcp_model`。构建脚本不自动登记、不猜测端口、不生成实例 YAML，也不根据旧源码目录覆盖预编译算法。

## 归档与运维

```bash
./docker/scripts/package.sh dcp-platform:latest /path/to/image.tar.gz
./docker/scripts/install.sh /path/to/image.tar.gz /path/to/compose.yaml
# --start 才启动显式 Compose
./docker/scripts/install.sh /path/to/image.tar.gz /path/to/compose.yaml --start
./docker/scripts/dcp-ctl.sh /path/to/compose.yaml status
```

旧 `dcp_plugin_host/dcp_model_host`、旧 Host 的 v2 插件 RPC 和自动扫描 ZIP 的入口已经退出交付范围。镜像构建与注册/计算烟测的实际结果见 docs/verification.md；缺少平台实测时不能由脚本合同推断镜像运行通过。
插件主动登记与目录可见性通过真实 RPC/业务事件观察；不安装或调用已移除的插件探针。
本机进程状态和目录登记分别报告，节点 WorkerProbe 继续用于节点管理。
