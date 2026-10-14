# 构建、部署与开发入口

所有正式构建、测试和组件清单由统一入口提供。旧 Host、自动扫描和解压插件、隐式启动和自动重启已退出。

| 入口 | 用法与职责 |
|---|---|
| build.sh | `./scripts/build.sh debug|release|prod`；自动恢复仓库离线源码包，优先系统 Conan 2.29.1；`--verbose` 查看详情，`DCP_BUILD_JOBS` 控制并行数 |
| run_tests.sh | `./scripts/run_tests.sh debug --suite platform --xml`；动态 CTest 标签选择并构建消费者 |
| verify.sh | format/tidy 选择文件或 --all，quick/full 组合验证；LLVM 18 |
| build/package.sh | `platform [debug|release]`、`plugin acoustic|model [debug|release]` |
| build/prepare_source_cache.sh | `[release|debug] [amd64|aarch64]`；VERSION 命名与完整 Conan 缓存 |
| build/prepare_offline_bundle.py | `--conan-home <已准备源码的缓存> [--conan <可执行文件>]`；按当前精确图增量刷新可入库的 recipe/source、清单和 SHA-256 |

组件包位于 `build/dist/dcp-<组件>-<VERSION>-linux-<架构>-<模式>.tar.gz`，确切名称以脚本输出为准。
构建默认保留阶段提示、编译进度、告警和错误；当前等级的 Conan 安装输出保存于
`build/<mode>/conan-install.log`。`./scripts/build.sh release --verbose`（或 `-v`）显示依赖清单、
CMake 配置信息和完整编译命令；首次依赖源码构建的实时编译输出仍保留。
在解包的组件目录执行 `./install.sh --prefix /opt/dcp`；prefix 是最终完整安装根，不追加目录名。
多个组件共享该根，须以同内容资产或批量事务协调升级。

~~~bash
/opt/dcp/bin/dcpctl start platform
/opt/dcp/bin/dcpctl start plugin acoustic_node01
/opt/dcp/bin/dcpctl status all --format=json
/opt/dcp/bin/dcpctl stop plugin acoustic_node01 --timeout 40
/opt/dcp/uninstall.sh acoustic
~~~

算法实例由组件清单和唯一 YAML 名称定位；上述插件示例要求已安装组件、登记实际摘要并准备实例配置。
完整事务、停止政策、Model 导入和 systemd 合同见 [deploy/README.md](deploy/README.md)。

## 源码开发运行

- `source scripts/dev/setup-host-env.sh [debug|release]`：设置构建运行库路径并进入 runtime/；只创建 logs/data/run，不扫描、复制或删除已有算法与配置。
- `./scripts/dev/run-platform.sh [debug|release] [platform.yaml]`：正式 Platform 前台执行，默认仓库 config/platform.yaml；端口由显式 YAML 设置。
- `./scripts/dev/run-plugin.sh dcp_acoustic|dcp_model <实例.yaml> [debug|release]`：具体插件前台执行，配置相对路径以 runtime/ 为基准。

这些入口不登记或迁移静态库、不重启进程；运行前显式准备实例配置、Schema 8 plugin.db 和外部 Model 包。
静态目录由权威 JSON 导入，Model 包按 `function_type + id` 对应的 `plugin_id` 明确绑定摘要。
验证范围与实际结果见 [docs/verification.md](../docs/verification.md)。
