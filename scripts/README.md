# 构建、部署与开发入口

正式构建、测试和发布包由统一入口提供。部署使用一个全量包和独立看门狗；Platform 不扫描、加载或启动算法。

| 入口 | 用法与职责 |
|---|---|
| build.sh | `./scripts/build.sh debug|release|prod`；自动恢复仓库离线源码包，优先系统 Conan 2.29.1；`--verbose` 查看详情，`DCP_BUILD_JOBS` 控制并行数 |
| run_tests.sh | `./scripts/run_tests.sh debug --suite platform --xml`；动态 CTest 标签选择并构建消费者 |
| verify.sh | format/tidy 选择文件或 --all，quick/full 组合验证；LLVM 18 |
| build/package.sh | `[debug|release]`，默认 release；一次打包 platform、acoustic、model |
| build/prepare_source_cache.sh | `[release|debug] [amd64|aarch64]`；VERSION 命名与完整 Conan 缓存 |
| build/prepare_offline_bundle.py | `--conan-home <已准备源码的缓存> [--conan <可执行文件>]`；按当前精确图增量刷新可入库的 recipe/source、清单和 SHA-256 |

全量包位于 `build/dist/dcp-<VERSION>-linux-<架构>-<模式>.tar.gz`，当前版本 1.6.1；同时生成 SHA-256 文件。
构建默认保留阶段提示、编译进度、告警和错误；当前等级的 Conan 安装输出保存于
`build/<mode>/conan-install.log`。`./scripts/build.sh release --verbose`（或 `-v`）显示依赖清单、
CMake 配置信息和完整编译命令；首次依赖源码构建的实时编译输出仍保留。
在解包的全量包目录执行 `./install.sh --prefix /opt/dcp`；prefix 是最终完整安装根，不追加目录名。
首次默认安装全部组件、选择 combined 并生成启用的 acoustic_node01；Model 宿主安装后等待导入实际模型。
首次默认安装器以 root 配置、启用并立即启动唯一的 dcp-watchdog.service。显式 `--service-manager manual`
运行相同看门狗，不写系统服务或设置开机启动。升级未指定管理方式时沿用原选择，并保留角色、启用状态和显式卸载。

~~~bash
/opt/dcp/bin/dcpctl watchdog status
/opt/dcp/bin/dcpctl role show
/opt/dcp/bin/dcpctl status all --format=json
/opt/dcp/bin/dcpctl plugin disable acoustic_node01
/opt/dcp/bin/dcpctl plugin uninstall acoustic
/opt/dcp/bin/dcpctl plugin install acoustic --source /path/to/full-package
/opt/dcp/bin/dcpctl plugin enable acoustic_node01
~~~

组件 install/uninstall 与实例 enable/disable 分别管理文件和持久启动意图；start/stop/restart 只改变当前运行状态。
重装必须显式提供匹配当前完整包身份、架构和构建模式的 source，不自动下载或缓存完整包。
算法实例由组件清单和唯一 YAML 名称定位；默认声学实例以外的实例需要准备有效配置。
完整事务、停止政策、Model 导入和 systemd 合同见 [deploy/README.md](deploy/README.md)。

## 源码开发运行

- `source scripts/dev/setup-host-env.sh [debug|release]`：设置构建运行库路径并进入 runtime/；只创建 logs/data/run，不扫描、复制或删除已有算法与配置。
- `./scripts/dev/run-platform.sh [debug|release] [platform.yaml]`：正式 Platform 前台执行，默认仓库 config/platform.yaml；端口由显式 YAML 设置。
- `./scripts/dev/run-plugin.sh dcp_plugin_acoustic|dcp_plugin_model <实例.yaml> [debug|release]`：具体插件前台执行，配置相对路径以 runtime/ 为基准。

这些入口不登记或迁移静态库、不重启进程；运行前显式准备实例配置、Schema 8 plugin.db 和外部 Model 包。
静态目录由权威 JSON 导入，Model 包按 `function_type + id` 对应的 `plugin_id` 明确绑定摘要。
验证范围与实际结果见 [docs/verification.md](../docs/verification.md)。
