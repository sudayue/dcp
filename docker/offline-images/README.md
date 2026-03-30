# 离线 Docker 镜像包（Dev / 分发）

本目录用于存放 **`docker save` 导出的 tar**，与 [docs/devcontainer-offline.md](../../docs/devcontainer-offline.md)、[docs/docker-offline-validation.md](../../docs/docker-offline-validation.md) 中的离线流程一致。

## 用途说明

| 场景 | 需要的 tar（按架构选一） |
|------|-------------------------|
| **VS Code / Cursor Dev Container 离线开发** | `dcp-dev-latest-*.tar` |
| **离线部署与运行**（[docker-compose.yml](../docker-compose.yml)、[`scripts/start.sh`](../scripts/start.sh) 等） | `dcp-runtime-latest-*.tar` |
| **排障 / 容器内 gdb、strace**（可选） | `dcp-runtime-debug-latest-*.tar` |

## 文件约定

以下以 `latest` 为例；若 `export-offline` 第二参为 `v1.0.0`，则文件名与 tag 中的 `latest` 均替换为 `v1.0.0`。

| 文件 | `docker load` 后的 tag |
|------|-------------------------|
| `dcp-dev-latest-amd64.tar` | `dcp-dev:export-latest-amd64` |
| `dcp-dev-latest-arm64.tar` | `dcp-dev:export-latest-arm64` |
| `dcp-runtime-latest-amd64.tar` | `dcp-runtime:export-latest-amd64` |
| `dcp-runtime-latest-arm64.tar` | `dcp-runtime:export-latest-arm64` |
| `dcp-runtime-debug-latest-amd64.tar` | `dcp-runtime-debug:export-latest-amd64` |
| `dcp-runtime-debug-latest-arm64.tar` | `dcp-runtime-debug:export-latest-arm64` |

一次生成上述 **6 个** tar：

```bash
./docker/scripts/build-image.sh export-offline ./docker/offline-images latest
```

输出目录也可改为 `./dist/docker-images` 等任意路径，再将 tar 拷贝到本目录或离线机。

## Runtime 构建依赖的基础镜像（可选）

[`Dockerfile.build`](../Dockerfile.build) 中 **`dcp-runtime` / `dcp-dev` 均以 `FROM ubuntu:22.04` 为基底**，文件首行 `# syntax=docker/dockerfile:1` 会在构建时拉取 BuildKit 语法镜像。

| 说明 |
|------|
| **仅运行**已导出的 `dcp-runtime-*.tar`（`docker load` 后启动容器）时，**不需要**再单独导入下表基础镜像——成品镜像已包含完整文件系统层。 |
| 在**无外网**环境需要**重新 `docker build` / buildx 构建** runtime（或 dev）时，应事先在有网机导出、在离线机按顺序 `docker load` 下列 tar，避免构建阶段 `docker pull` 失败。 |

| 文件 | `docker load` 后 |
|------|------------------|
| `base-ubuntu-22.04-amd64.tar` | `ubuntu:22.04`（linux/amd64） |
| `base-ubuntu-22.04-arm64.tar` | `ubuntu:22.04`（linux/arm64） |
| `base-dockerfile-frontend-1.tar` | `docker/dockerfile:1`（与 Dockerfile 语法前端一致；单文件，与宿主架构无关） |

导出（需能访问镜像仓库）：

```bash
./docker/scripts/build-image.sh export-runtime-deps ./docker/offline-images
```

默认输出目录为 `./docker/offline-images`。导入示例：

```bash
docker load -i docker/offline-images/base-ubuntu-22.04-amd64.tar
docker load -i docker/offline-images/base-dockerfile-frontend-1.tar
```

## 与 `dcp:latest` 对齐（运行 Master / Worker）

[docker-compose.yml](../docker-compose.yml) 与 [`scripts/start-master.sh`](../scripts/start-master.sh) 等默认使用镜像 **`dcp:latest`**，与离线导入后的 tag **`dcp-runtime:export-*`** 不一致。在离线机 `docker load` 运行镜像后，请按实际架构打别名，例如 amd64：

```bash
docker tag dcp-runtime:export-latest-amd64 dcp:latest
```

然后再执行 `docker compose up` 或 `./docker/scripts/start.sh`。

## 重新生成（有网环境）

**批量（推荐）**：见上文 `export-offline ./docker/offline-images latest`。

**单镜像手动**（示例：amd64 dev；runtime / runtime-debug 同理，替换 `build-dev` 为 `build-runtime` / `build-runtime-debug`，tag 与文件名按上表）：

```bash
./docker/scripts/build-image.sh build-dev release dcp-dev:offline-amd64 linux/amd64
docker tag dcp-dev:offline-amd64 dcp-dev:export-latest-amd64
docker save dcp-dev:export-latest-amd64 -o docker/offline-images/dcp-dev-latest-amd64.tar
```

```bash
./docker/scripts/build-image.sh build-runtime release dcp-runtime:offline-amd64 linux/amd64
docker tag dcp-runtime:offline-amd64 dcp-runtime:export-latest-amd64
docker save dcp-runtime:export-latest-amd64 -o docker/offline-images/dcp-runtime-latest-amd64.tar
```

```bash
./docker/scripts/build-image.sh build-runtime-debug release dcp-runtime-debug:offline-amd64 linux/amd64
docker tag dcp-runtime-debug:offline-amd64 dcp-runtime-debug:export-latest-amd64
docker save dcp-runtime-debug:export-latest-amd64 -o docker/offline-images/dcp-runtime-debug-latest-amd64.tar
```

## 版本控制

单个 tar 体积通常为数百 MB 至数 GB，**默认被仓库根目录 `.gitignore` 忽略**，避免误提交撑爆 Git 历史。

若需纳入版本库，请使用 **Git LFS** 跟踪 `docker/offline-images/*.tar`，或改为在 CI/制品库发布附件，本目录仅保留说明与路径约定。
