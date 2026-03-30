# DCP - Distributed Compute Platform

基于 brpc 的分布式计算平台，当前采用 `Master + Worker + Plugin Process` 架构。  
Master 负责接收 HTTP 请求和调度作业，Worker 负责执行与结果回传，算法插件以独立 brpc 进程形式运行，由 Worker 在本机拉起并调用。

## 当前架构

```text
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process
```

- Master: 作业接收、状态管理、Worker 路由
- Worker: 插件包发现、插件进程管理、任务转发
- Plugin Process: 独立算法进程，当前提供 Bellhop 插件

## 构建方式（唯一推荐路径）

依赖由 **Ubuntu 22.04 多阶段镜像** 提供：在 `dcp-dev` 阶段从源码编译 **brpc 1.16.0** 并安装到 **`/usr/local`**，工程通过 **`find_package`** 解析依赖。

更完整的「镜像 → 编译 → 打包 → 测试」顺序说明见 **[docs/container-workflow.md](docs/container-workflow.md)**。

### 1) 开发镜像 `dcp-dev`（本地单架构加载）

```bash
./docker/scripts/build-image.sh build-dev release dcp-dev:latest linux/amd64
# ARM64 宿主或需 arm64 镜像时：
./docker/scripts/build-image.sh build-dev release dcp-dev:latest linux/arm64
```

在 **x86 宿主机**上构建 `linux/arm64` 时，Docker 往往通过 **QEMU 模拟**执行容器内的编译器；镜像在「构建平台与目标平台不一致」时会自动降低 `cmake --build` 并行度，以减少模拟环境下 GCC 崩溃风险。若仍失败，可显式串行编译：在 `docker buildx build` 中增加 `--build-arg DCP_CMAKE_JOBS=1`（使用 [`docker/scripts/build-image.sh`](docker/scripts/build-image.sh) 时，在该脚本里调用 `docker buildx build` 的位置追加同一参数即可），或升级 Docker/QEMU、提高 Docker 可用内存，或在 **原生 ARM64** 机器或 CI Runner 上构建该架构镜像。

进入容器后在挂载的工作区编译：

```bash
docker run --rm -it -v "$(pwd)":/workspace -w /workspace dcp-dev:latest bash
export CMAKE_PREFIX_PATH=/usr/local
./bin/build.sh debug
```

或使用 **Dev Container**：打开仓库后选择 “Reopen in Container”（[.devcontainer/devcontainer.json](.devcontainer/devcontainer.json)，目标 `dcp-dev`）。

### 2) 运行镜像 `dcp-runtime`（最小）

```bash
./docker/scripts/build-image.sh build-runtime release dcp-runtime:latest linux/amd64
```

### 3) 运行镜像 `dcp-runtime-debug`（含 gdb / strace 等排障工具）

```bash
./docker/scripts/build-image.sh build-runtime-debug release dcp-runtime-debug:latest linux/amd64
```

### 4) 离线分发（`docker save` / `docker load`）

在可联网环境导出每架构 tar（共 6 个文件：dev / runtime / runtime-debug × amd64 / arm64）：

```bash
./docker/scripts/build-image.sh export-offline ./dist/docker-images v1.0.0
```

离线机器导入：

```bash
docker load -i dcp-dev-v1.0.0-amd64.tar
```

导入后可在本机用 **`docker run`** 或 **VS Code / Cursor Dev Container** 开发。若环境 **无外网**，请使用离线专用配置 **[`.devcontainer/offline/devcontainer.json`](.devcontainer/offline/devcontainer.json)**（`image` 指向已加载的 `dcp-dev:export-…`，避免再次 `docker build`），步骤见 **[docs/devcontainer-offline.md](docs/devcontainer-offline.md)**。

### 5) 多架构推送到镜像仓库（可选）

```bash
./docker/scripts/build-image.sh push-multiarch dev release your-registry/dcp-dev:latest
./docker/scripts/build-image.sh push-multiarch runtime release your-registry/dcp/runtime:latest
```

验证 manifest：

```bash
docker buildx imagetools inspect your-registry/dcp-dev:latest
```

### 6) 本机构建（需自行安装 brpc 等到 `/usr/local` 或设置 `CMAKE_PREFIX_PATH`）

```bash
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=/usr/local -DBUILD_TESTING=ON
cmake --build build/debug -j"$(nproc)"
```

或使用 `./bin/build.sh debug`（等价于上述 configure + build）。

## 快速运行（开发产物路径）

### 启动 Master

```bash
./build/debug/src/master/dcp_master
```

### 启动 Worker

```bash
./build/debug/src/worker/dcp_worker \
  --master_endpoint=127.0.0.1:8710 \
  --worker_endpoint=127.0.0.1:8720 \
  --plugin_dir=./build/debug/plugins
```

说明：`plugin_dir` 指向插件包根目录；Bellhop 插件生成到 `build/debug/plugins/bellhop/`。

### HTTP 端到端测试

```bash
./bin/run_tests.sh debug --suite http-e2e
```

### 打包

```bash
./bin/package.sh debug
```

## CI 示例（同一多架构 tag）

```yaml
jobs:
  build:
    runs-on: ubuntu-latest
    container:
      image: your-registry/dcp-dev:latest
    steps:
      - uses: actions/checkout@v4
      - run: cmake -S . -B build/release -G Ninja -DCMAKE_PREFIX_PATH=/usr/local -DBUILD_TESTING=ON
      - run: cmake --build build/release -j"$(nproc)"
      - run: ctest --test-dir build/release --output-on-failure
```

## 目录结构

```text
dcp/
├── bin/                    # 构建、打包、测试脚本（见 bin/README.md）
├── cmake/                  # Find 模块与 DcpDependencies.cmake（见 cmake/README.md）
├── config/                 # Master / Worker 配置
├── docker/                 # Dockerfile.build、镜像与运行脚本（见 docker/README.md）
├── docs/                   # 架构、开发、使用文档
├── plugins/                # 算法插件源码（如 plugins/bellhop）
├── src/
│   ├── common/             # 公共库 dcp_common（见各目录 README.md）
│   ├── master/
│   ├── worker/
│   └── algorithm/
└── test/
```

## 核心文档

- [当前项目使用手册](docs/user-guide.md)
- [当前系统架构](docs/architecture.md)
- [插件开发说明](docs/plugin-architecture.md)
- [开发者指南](docs/developer-guide.md)
- [新增依赖说明（Docker + CMake）](docs/adding-dependencies.md)
- [容器工作流：镜像、编译、打包、测试](docs/container-workflow.md)
- [测试说明](test/README.md)
- [离线镜像验证步骤](docs/docker-offline-validation.md)
- [无外网环境使用 Dev Container](docs/devcontainer-offline.md)
