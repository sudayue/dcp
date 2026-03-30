# 无外网环境下使用 VS Code / Cursor Dev Container

适用于：**本机已安装 Docker，但无法访问公网**（不能 `docker pull`、不能从扩展市场下载）。与 [docker-offline-validation.md](docker-offline-validation.md) 中的镜像导入步骤衔接。

## 1. 在有网环境准备镜像 tar

使用项目脚本导出（与 [container-workflow.md](container-workflow.md) 一致）：

```bash
./docker/scripts/build-image.sh export-offline ./dist/docker-images latest
```

**仓库内约定目录**：可将对应架构的 `dcp-dev-*.tar`（如 `dcp-dev-latest-amd64.tar`）放在 **[docker/offline-images](../docker/offline-images)**（与 `dist/docker-images` 二选一即可；详见该目录 README）。将 tar 拷贝到离线机任意路径均可。

## 2. 离线机导入镜像

```bash
docker load -i dcp-dev-latest-amd64.tar
```

导入后开发镜像 tag 为 **`dcp-dev:export-latest-amd64`**（`version_label` 与脚本第二参一致；若为 `v1.0.0` 则为 `dcp-dev:export-v1.0.0-amd64`）。可用 `docker images | grep dcp-dev` 核对。

ARM64 使用 `dcp-dev-latest-arm64.tar`，tag 为 **`dcp-dev:export-latest-arm64`**。

## 3. 使用离线专用 Dev Container 配置

默认 [.devcontainer/devcontainer.json](../.devcontainer/devcontainer.json) 使用 **`build`**，在无外网且本地缺少基础镜像层时可能无法完成构建。

离线请使用 **[.devcontainer/offline/devcontainer.json](../.devcontainer/offline/devcontainer.json)**：通过 **`image`** 直接引用已 `docker load` 的镜像，**不再执行 `docker build`**。

在 VS Code / Cursor 中：

1. 命令面板执行 **“Dev Containers: Open Folder in Container…”**（或 **“在容器中重新打开”** 相关命令）。
2. 若提示选择配置，选择 **`offline`**（或指向 `.devcontainer/offline/devcontainer.json` 的配置）。

若你的镜像 tag 与文件内默认不一致（例如使用了 `v1.0.0`），任选其一：

- 编辑 `.devcontainer/offline/devcontainer.json`，将 `image` 改为实际 tag；或  
- 执行 `docker tag dcp-dev:export-v1.0.0-amd64 dcp-dev:export-latest-amd64` 与配置中的名字对齐（示例）。

## 4. 扩展（无法从市场下载时）

离线配置中 **未** 声明需联网安装的扩展，避免启动时长时间重试失败。

请在有网环境从扩展市场下载 **`.vsix`**，拷贝到离线机后，在容器连接成功界面使用 **“从 VSIX 安装”** 安装至少：

- CMake Tools（`ms-vscode.cmake-tools`）
- C/C++（`ms-vscode.cpptools`）

**Dev Containers** 功能需在**宿主机**的编辑器中预先安装；无需在容器内安装 `ms-vscode-remote.remote-containers`。

## 5. 与默认 `devcontainer.json` 的差异

| 项 | 默认 [.devcontainer/devcontainer.json](../.devcontainer/devcontainer.json) | 离线 [.devcontainer/offline/devcontainer.json](../.devcontainer/offline/devcontainer.json) |
|----|----------------------------------------------------------------------------|-------------------------------------------------------------------------------------------|
| 镜像来源 | `build` + Dockerfile | 本地已有 `image` |
| 适用场景 | 可联网构建或本机已有完整构建缓存 | 仅 `docker load`、无外网 |
| 扩展 | 声明自动安装 | 不声明，需 VSIX 或自建镜像内预装 |
