# docker — 镜像与运行脚本

## 镜像与构建

- **[Dockerfile.build](Dockerfile.build)**：多阶段镜像（`dcp-dev` / `dcp-builder` / `dcp-runtime` / `dcp-runtime-debug`）。
- **[scripts/build-image.sh](scripts/build-image.sh)**：`build-dev`、`build-runtime`、`export-offline`、`export-runtime-deps`（runtime 构建用基础镜像离线包）等入口。

说明：日常开发流程见 [docs/container-workflow.md](../docs/container-workflow.md)。

## 运行与编排

- **[scripts/start.sh](scripts/start.sh)** 及 `start-master.sh`、`start-worker.sh` 等：与 `dcp-runtime` 镜像配合的启动参考。
- **[docker-compose.yml](docker-compose.yml)**：本地组合示例（按环境调整）。

## 离线镜像包目录

- **[offline-images](offline-images)**：存放 `docker save` 产出的 `dcp-dev-*.tar` 等（默认 git 忽略大文件，见目录内 README）。与 Dev Container 离线说明见 [docs/devcontainer-offline.md](../docs/devcontainer-offline.md)。

## 相关

- [docs/docker-offline-validation.md](../docs/docker-offline-validation.md)
