# docker — 镜像与运行脚本

## 镜像与构建

- **[Dockerfile.build](Dockerfile.build)**：多阶段镜像（`dcp-dev` / `dcp-builder` / `dcp-runtime` / `dcp-runtime-debug`）。
- **[scripts/build-image.sh](scripts/build-image.sh)**：`build-dev`、`build-runtime`、`export-offline` 等入口。

说明：日常开发流程见 [docs/container-workflow.md](../docs/container-workflow.md)。

## 运行与编排

- **[scripts/start.sh](scripts/start.sh)** 及 `start-master.sh`、`start-worker.sh` 等：与 `dcp-runtime` 镜像配合的启动参考。
- **[docker-compose.yml](docker-compose.yml)**：本地组合示例（按环境调整）。

## 相关

- [docs/docker-offline-validation.md](../docs/docker-offline-validation.md)
