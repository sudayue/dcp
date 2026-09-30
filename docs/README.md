# DCP 文档

DCP（Distributed Compute Platform）是基于 brpc 的分布式计算平台。

## 文档导航

| 文档 | 说明 |
|------|------|
| [architecture.md](architecture.md) | 系统架构、身份与路由、源码模块与调用链 |
| [reference.md](reference.md) | 开发者指南、插件子系统、HTTP 接口、配置参考、部署指南与提交规范 |
| [verification.md](verification.md) | 工具版本、格式与静态检查入口、验证矩阵和诊断处理 |
| [northbound-concurrency-evolution.md](northbound-concurrency-evolution.md) | 北向 HTTP 并发模型演进备忘（bthread 化方向、触发条件与替代阶梯） |
| [release-notes-2.2.0.md](release-notes-2.2.0.md) | DCP 2.2.0 主要变更、兼容性和验收结果 |
| [release-notes-2.1.1.md](release-notes-2.1.1.md) | DCP 2.1.1 历史发布说明（Schema v4 时点） |
| [remediation/README.md](remediation/README.md) | DCP 2.1.1 整改归档摘要 |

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
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/model/1/jobs \
  -H "Content-Type: application/json" \
  -d '{"freq":100}'

# 提交作业（同步）
curl -X POST http://127.0.0.1:8710/api/dcp/v1/plugins/model/1/calculate \
  -H "Content-Type: application/json" \
  -d '{"freq":100}'

# 查询作业
curl "http://127.0.0.1:8710/api/dcp/v1/jobs/<job_id>"

# 查询插件目录（唯一发现入口）
curl http://127.0.0.1:8710/api/dcp/v1/plugins
```

> `model_info/` 目录为外部机构模型包的 `model_info.json` 元数据参考样例
> （声明 name/version/dynamic_link_lib_name/calc_function_name 等），仅供打包参照，
> 无代码消费者。

## 项目结构

```
dcp/
├── cmake/           # CMake 模块与依赖
├── config/          # 共享配置模板
├── conan/           # Conan profile 与自建 recipe
├── docker/          # 镜像与容器脚本
├── docs/            # 当前文档
├── plugins/         # 随源码构建的 IPlugin 示例
├── resources/db/    # plugin.db Schema、基线数据与迁移
├── scripts/         # 构建、测试与部署脚本
├── src/
│   ├── common/      # 协议、配置、日志和运行时支持
│   ├── master/      # Master 服务
│   ├── worker/      # Worker 服务
│   ├── plugins/     # PluginRuntime、ModelHost、PluginHost 与内部合同
│   └── standalone/  # 单机组合入口
├── test/            # unit/integration/system 与脚本测试
├── conanfile.py     # Conan 2 依赖声明
└── VERSION          # 统一版本号
```

各子目录下另有简短 `README.md` 说明模块职责。
