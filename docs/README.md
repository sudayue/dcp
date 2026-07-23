# DCP 文档

DCP（Distributed Compute Platform）是基于 brpc 的分布式计算平台。

## 文档导航

| 文档 | 说明 |
|------|------|
| [architecture.md](architecture.md) | 系统架构、身份与路由、源码模块与调用链 |
| [reference.md](reference.md) | 开发者指南、插件子系统、HTTP 接口、配置参考、部署指南与提交规范 |

## 快速开始

```bash
# 编译
./scripts/build.sh debug

# 启动 Master
./build/debug/src/master/dcp_master --config=config/dcp.yaml

# 启动 Worker
./build/debug/src/worker/dcp_worker --config=config/dcp.yaml

# 启动 Standalone
./build/debug/src/standalone/dcp_standalone --config=config/dcp.yaml

# 提交作业（异步）
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/model/0/jobs \
  -H "Content-Type: application/json" \
  -d '{"freq":100}'

# 提交作业（同步）
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/model/0/calculate \
  -H "Content-Type: application/json" \
  -d '{"freq":100}'

# 查询作业
curl "http://127.0.0.1:8710/api/dcp/v1/jobs/<job_id>"

# 查询算法
curl http://127.0.0.1:8710/api/dcp/v1/algorithms

# 查询模型元数据
curl http://127.0.0.1:8710/api/dcp/v1/models
```

## 项目结构

```
dcp/
├── scripts/               # 构建、测试、部署脚本
├── cmake/           # CMake 模块与依赖
├── config/          # 配置文件（dcp.yaml）
├── docker/          # 镜像与运行脚本
├── docs/            # 文档（本目录）
├── plugins/         # 算法插件（如 bellhop、demo_model）
├── scripts/         # 安装/卸载/启停脚本
├── src/
│   ├── common/      # 公共协议、配置、运行时支持与日志目标
│   ├── master/      # Master 服务
│   ├── worker/      # Worker 服务
│   └── standalone/  # 单机模式入口
├── test/            # 测试
├── conanfile.py     # Conan 2 依赖声明
└── conan/           # Conan 资产（profiles + 自建 recipes）
    ├── profiles/    # Conan profile（amd64/aarch64）
    └── recipes/     # 自建 Conan recipe（brpc）
```

各子目录下另有简短 `README.md` 说明模块职责。
