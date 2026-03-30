# 容器：镜像生成、编译、打包与测试

本文给出 **日常开发** 推荐的顺序；**离线/多架构验收** 的专项步骤见 [docker-offline-validation.md](docker-offline-validation.md)。

## 前提

- 已安装 Docker，并启用 `docker buildx`（多架构构建见 `build-image.sh` 内说明）。
- 推荐在仓库根目录执行下文命令。

## 1. 生成镜像

开发、运行与调试镜像均由 [`docker/Dockerfile.build`](../docker/Dockerfile.build) 多阶段构建，入口为 [`docker/scripts/build-image.sh`](../docker/scripts/build-image.sh)。

| 用途 | 命令示例（按需改 tag 与平台） |
|------|-------------------------------|
| 开发镜像（工具链 + brpc@`/usr/local`） | `./docker/scripts/build-image.sh build-dev release dcp-dev:latest linux/amd64` |
| 最小运行镜像 | `./docker/scripts/build-image.sh build-runtime release dcp-runtime:latest linux/amd64` |
| 运行镜像 + gdb/strace 等 | `./docker/scripts/build-image.sh build-runtime-debug release dcp-runtime-debug:latest linux/amd64` |

ARM64 宿主或目标为 `linux/arm64` 时，将最后一参改为 `linux/arm64`。

也可使用 **Dev Container**：[`.devcontainer/devcontainer.json`](../.devcontainer/devcontainer.json)，等价于在 `dcp-dev` 环境中开发。

## 2. 容器内编译

挂载当前仓库，在容器内配置 `CMAKE_PREFIX_PATH` 后使用项目脚本：

```bash
docker run --rm -it -v "$(pwd)":/workspace -w /workspace dcp-dev:latest bash
export CMAKE_PREFIX_PATH=/usr/local
./bin/build.sh debug
# 或 release：
# ./bin/build.sh release
```

产物位于 `build/<debug|release>/`；插件在 `build/<mode>/plugins/<plugin_id>/`（如 `plugins/bellhop`）。

## 3. 打包

在**已编译**的前提下，于仓库根执行：

```bash
./bin/package.sh debug
# 或
./bin/package.sh release
```

输出为 `dist/dcp-<version>-<mode>-<arch>.tar.gz`（版本来自 `scripts/release/VERSION`，缺省为 `dev`）。详见 [`bin/package.sh`](../bin/package.sh) 注释。

运行镜像内的制品由多阶段构建中的 `dcp-builder` 阶段生成，逻辑与本地 `package.sh` 发布布局一致，见 `Dockerfile.build`。

## 4. 测试

在**已配置且编译成功**的构建目录上，使用统一入口（与本地相同）：

```bash
./bin/run_tests.sh debug
```

常用集合示例：

```bash
./bin/run_tests.sh debug --suite unit
./bin/run_tests.sh debug --suite plugin
./bin/run_tests.sh debug --suite http-e2e
```

完整说明、用例列表与 `ctest` 关系见 [test/README.md](../test/README.md)。HTTP 端到端依赖可访问的 Master/Worker 与网络环境，详见该文档。

## 5. 离线分发镜像

在可联网环境导出 tar，离线机 `docker load` 后重复「容器内编译 / 测试」即可：

```bash
./docker/scripts/build-image.sh export-offline ./dist/docker-images v1.0.0
```

细节与双架构验收见 [docker-offline-validation.md](docker-offline-validation.md)。

## 6. 相关脚本与文件

| 路径 | 说明 |
|------|------|
| [`docker/scripts/build-image.sh`](../docker/scripts/build-image.sh) | `build-dev` / `build-runtime` / `export-offline` 等 |
| [`docker/scripts/start.sh`](../docker/scripts/start.sh) | 运行期启动参考（与 runtime 镜像配合） |
| [`bin/build.sh`](../bin/build.sh) | CMake 配置 + Ninja 构建 |
| [`bin/package.sh`](../bin/package.sh) | 打 tar.gz 发布包 |
| [`bin/run_tests.sh`](../bin/run_tests.sh) | CTest / 套件封装 |
