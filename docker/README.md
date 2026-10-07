# DCP Docker 交付

镜像使用正式 platform 组件安装清单。相同 `dcp_platform` 按配置启用 combined/control/execution，
combined 本地直接派发；计算仍在独立的 `dcp_acoustic_tl` 或 `dcp_model` 容器中通过 v4 RPC 完成。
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

## 配置和身份

平台配置安装于 `/opt/dcp/conf/platform.yaml`；三角色样例位于 `conf/examples/platform/`。
插件实例配置安装于 `/opt/dcp/conf/plugins/<组件>/`。示例需复制为实例 YAML，设置稳定的监听/
公告/节点端点、唯一实例名、日志和停止期限。路径相对 `/opt/dcp`。host 网络须避免端口重复。

静态身份库必须由正式 `dcpctl`/`tools/register-plugin.py` 入口显式初始化、检查并登记实际产物；不能从 Model 名称或 ZIP 摘要推造 plugin_id。身份库挂载到 `/opt/dcp/db/plugin.db`。Builtin 摘要绑定镜像内实际程序，Model 包使用 `model_info.json + lib/`，按实际包摘要登记。登记流程见 [接口参考](../docs/reference.md)。

```bash
# 先准备 docker/db/plugin.db 和 docker/instances/acoustic_tl.yaml，再校验配置
# 此命令只校验 Compose，不启动服务。
docker compose -f docker/docker-compose.platform.yml config --quiet
# 用户部署时显式启动
docker compose -f docker/docker-compose.platform.yml up -d
```

独立插件镜像入口仅接收 `dcp_model|dcp_acoustic_tl` 和实例 YAML，通过 `exec` 转交信号。没有实例配置时明确失败。静态身份库与 Model 目录由调用者准备和挂载。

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
