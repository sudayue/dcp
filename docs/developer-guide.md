# DCP 开发者指南

## 1. 当前开发模型

项目当前采用：

- Master / Worker 主体服务
- Plugin Process 独立算法进程
- Worker 与 Plugin 统一使用 brpc 通信

开发时不要再新增：

- `dlopen`
- `.so` 插件接口
- `dcp_plugin_*` C ABI

## 2. 关键目录

```text
src/common/       # 公共 proto、模型、插件运行时
src/master/       # Master 代码
src/worker/       # Worker 代码
src/algorithm/    # 算法核心库（含 bellhop_core）
plugins/          # 插件源码与清单（如 plugins/bellhop）
test/             # 测试
```

## 3. 新增插件的方式

新增插件时，按 Bellhop 模式实现：

1. 在 `plugins/<plugin_name>/` 下创建插件目录（根 `CMakeLists.txt` 中 `add_subdirectory`）
2. 提供 `plugin.yaml`
3. 实现一个 brpc 服务进程
4. 暴露 `Handshake / Execute / HealthCheck`
5. 构建后将插件可执行文件输出到 `build/<mode>/plugins/<plugin_name>/bin/`

## 4. 插件 manifest

当前 `plugin.yaml` 最小字段：

- `plugin_id`
- `plugin_version`
- `protocol_version`
- `display_name`
- `entry`
- `algorithms`
- `default_timeout_ms`
- `enabled`

## 5. 编译

```bash
./bin/build.sh debug
./bin/build.sh release
./bin/package.sh debug
```

## 6. 测试

```bash
./bin/run_tests.sh debug
./bin/run_tests.sh debug --suite http-e2e
```

当前与插件相关的关键测试：

- `dcp_common_plugin_runtime_manager_test`
- `dcp_worker_service_impl_test`
- `dcp_worker_execution_test`

## 7. 代码约束

- Worker 不直接链接算法实现
- 算法执行必须通过插件进程完成
- Master 不感知插件内部实现
- 插件协议改动优先通过 `plugin_runtime.proto` 管理

## 8. 推荐调试顺序

1. 单独构建插件目标
2. 确认 `build/<mode>/plugins/<name>/plugin.yaml` 生成
3. 启动 Worker，观察插件握手日志
4. 调用 `GET /api/v1/algorithms` 检查算法是否可见
5. 跑 `bin/run_tests.sh debug --suite http-e2e`

## 9. 新增系统库 / 第三方库

新增依赖时：在 `docker/Dockerfile.build` 的 `dcp-dev` 中安装或从源码装到 `/usr/local`；在 `cmake/DcpDependencies.cmake` 中 `find_package` 并统一为 `dcp::` 风格别名后在各目标上 `target_link_libraries`。离线场景用镜像 `export-offline` 保证环境一致。

完整步骤、与 `dcp_external_includes` 的关系及多架构注意点见 **[新增依赖说明](adding-dependencies.md)**。
