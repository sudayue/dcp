# Docker 多架构与离线镜像验证清单

**日常开发主路径**（生成镜像 → 容器内编译 → 打包 → 测试）见 [container-workflow.md](container-workflow.md)。

本文档用于在 **x86_64** 与 **aarch64** 环境上人工验收：镜像构建、离线 tar、`dcp-dev` 内编译、运行与调试镜像工具，作为上文的**离线/多架构**补充。

## 1. 前提

- 已安装 Docker 与 `docker buildx`
- `export-offline` 在单机上对 **amd64** 与 **arm64** 分别构建时，非本机架构可能走 QEMU（较慢属正常）；跨架构时镜像会默认限制 `cmake --build` 并行度。若 QEMU 下编译仍偶发失败，可在 `docker buildx build` 中附加 `--build-arg DCP_CMAKE_JOBS=1`，或改在对应架构原生环境构建。

## 2. 构建并导出离线包

```bash
./docker/scripts/build-image.sh export-offline ./dist/docker-images v1.0.0
```

也可将输出目录直接设为 `docker/offline-images/`，与仓库内 [docker/offline-images/README.md](../docker/offline-images/README.md) 的托管约定一致。

应生成 6 个文件：

- `dcp-dev-v1.0.0-{amd64,arm64}.tar`
- `dcp-runtime-v1.0.0-{amd64,arm64}.tar`
- `dcp-runtime-debug-v1.0.0-{amd64,arm64}.tar`

若需在**完全无外网**环境下**重新构建**镜像（而非仅 `docker load` 成品），另需基础层包：`./docker/scripts/build-image.sh export-runtime-deps ./docker/offline-images`（`ubuntu:22.04` 与 `docker/dockerfile:1`），详见 [docker/offline-images/README.md](../docker/offline-images/README.md) 中「Runtime 构建依赖的基础镜像」。

## 3. 离线导入

```bash
docker load -i dcp-dev-v1.0.0-amd64.tar
docker load -i dcp-runtime-v1.0.0-amd64.tar
docker load -i dcp-runtime-debug-v1.0.0-amd64.tar
```

导入后镜像 tag 形如 `dcp-dev:export-v1.0.0-amd64`（以 `export-offline` 脚本实际打 tag 为准）。

使用 **VS Code / Cursor Dev Container** 且本机**无外网**时，请改用 `image` 方式的配置，见 [devcontainer-offline.md](devcontainer-offline.md)。

## 4. 在 dev 镜像内编译 DCP

```bash
docker run --rm -it -v "$(pwd)":/workspace -w /workspace dcp-dev:export-v1.0.0-amd64 bash
export CMAKE_PREFIX_PATH=/usr/local
./bin/build.sh debug
```

## 5. 运行镜像 smoke

使用 `dcp-runtime` 镜像按项目 `docker/scripts/start.sh` 启动（或参考镜像 `CMD`）。

## 6. runtime-debug 工具检查

```bash
docker run --rm dcp-runtime-debug:export-v1.0.0-amd64 gdb --version
docker run --rm dcp-runtime-debug:export-v1.0.0-amd64 strace -V
docker run --rm dcp-runtime-debug:export-v1.0.0-amd64 ss -lntp
```

## 7. 双宿主交叉验证（建议）

- 在 **x86_64** 与 **aarch64** 各执行一次 `export-offline` 或分别 `build-dev` 两个平台，确认产物与加载无报错。
