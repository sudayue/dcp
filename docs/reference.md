# DCP 参考手册

适用于当前源码；版本以 VERSION 为准。架构见 [architecture.md](architecture.md)，
断面计算示例见源码仓库 plugins/acoustic/examples/FastAcoustic/Request.json，结果仅支持CBOR（application/cbor，acoustic_cbor_v1），验证结论见 [verification.md](verification.md)。

自有 C++、Proto、HTTP 和配置字段不含单位后缀。物理量的单位在字段注释中声明；
容量采用 Size/size 名称并以字节计数，内部整数期限和保留期以毫秒计数。
YAML 的 platform.invocation_timeout、Model execution_timeout 及对应 describe_config 字段使用整数秒；CLI `--timeout` 仍按秒接收。
改名不改变数值、默认值、Proto 字段编号或二进制编码。brpc 等外部 API、冻结参考数据和
既有数据库持久化布局保持原合同，由边界适配到当前字段名。

环境读取和物理参数准备由 Global 的 CalTL 负责；DCP 只接收已准备物理 JSON。
环境、观测、来源回退和最终业务合成继续由原 CalTL 负责。配置见
[FastAcoustic 插件](../plugins/acoustic/src/README.md)。
协议与科学含义见 [断面协议](prepared-field-protocol.md)，验证范围见 [验证指南](verification.md)。
Global 调用端接入的当前状态与验收条件见 [当前待办](work-items.md)。

## 1. 构建与检查

```bash
./scripts/build.sh debug
./scripts/build.sh release
python3 scripts/run_tests.py debug -- --parallel 4
python3 scripts/run_tests.py release --suite fast_acoustic
python3 scripts/run_tests.py debug --list --suite system
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 scripts/verify.py format <本次修改的手写文件>
python3 scripts/verify.py tidy --mode debug <本次修改的编译单元>
git diff --check
```

自有代码 C++20、GCC/G++ 13+、CMake 3.16+、Ninja、Conan 2；格式与静态分析为 LLVM 18。
FastAcoustic 原核与 Model 测试算法固定 C++17。Abseil/protobuf/brpc 保持版本并统一使用 C++20；
其余 Conan 依赖保留原构建标准。共享 nlohmann JSON 固定 C++17 功能面，关闭三路比较和 ranges。
外部 Model 的 string_ref/cstr 包无需重编；string_ref 沿用 libstdc++11 ABI，cstr 输出仍由宿主 free。
兼容范围不包含旧 string ABI 或不同标准库，不增加包元数据或改变协议。
正式程序均在 `build/<mode>/bin/`：dcp_platform、dcp_plugin_acoustic、dcp_plugin_model。
插件二进制统一使用 `dcp_plugin_` 前缀；安装组件仍为 acoustic/model，逻辑插件身份不随程序名变化。
默认构建不编译测试；run_tests 按选中的 CTest 标签增量构建对应消费者。
build.sh 和 run_tests.py 的消费者编译共用 `DCP_BUILD_JOBS` 正整数限制，未设置或为空时使用 `nproc`；
测试执行并行度仍由传给 CTest 的 `--parallel` 单独控制。
默认构建输出保留阶段提示、编译进度、告警和错误，省略 Conan 依赖清单及 CMake 信息级消息。
使用 `./scripts/build.sh release --verbose`（或 `-v`）查看依赖详情、配置消息和完整编译命令。
当前等级的 Conan 安装输出实时显示并保存于 `build/<mode>/conan-install.log`；详细模式可获取完整依赖清单。
模块 suite 为 contracts/infra/transport/platform/plugin_framework/model/fast_acoustic/scripts/http-e2e，
层级为 unit/integration/system；all 选择全部当前注册测试。
多 suite 取并集，再与 regex 取交集；未知选择和空命中报错，不算通过。

### 依赖、开发与静态库工具

依赖准备、全量缓存中转和入库源码分发统一由 `scripts/build/dependencies.py` 提供：

```bash
python3 scripts/build/dependencies.py prepare
python3 scripts/build/dependencies.py source-cache release amd64
python3 scripts/build/dependencies.py offline-bundle --conan-home /path/to/prepared-cache
python3 scripts/build/dependencies.py version
```

`source-cache` 会编译并保存 recipe/source/binary 全量缓存；`offline-bundle` 从已准备缓存生成受控
recipe/source 分发，不联网编译、不携带 binary。默认构建自动调用准备流程，无需手工重复登记。
`build.sh --cache-restore <归档>` 存在同名 `.sha256` 时，使用其中唯一的摘要校验指定归档；
归档和摘要可一起移位，摘要中记录的原路径不参与文件选择，校验失败不恢复缓存。

源码开发使用统一前台启动器；模式默认 debug，Platform 可使用仓库默认配置，声学插件显式提供实例配置，
Model 与声学插件均使用实例 YAML：

```bash
source scripts/dev/setup-host-env.sh debug
./scripts/dev/run.sh dcp_platform
./scripts/dev/run.sh dcp_platform release /path/to/platform.yaml
./scripts/dev/run.sh dcp_plugin_acoustic /path/to/acoustic.yaml
./scripts/dev/run.sh dcp_plugin_model release /path/to/model.yaml --inspect
```

启动器准备运行库环境并进入 runtime/，Platform/声学相对配置在切换目录前解析；Model 路径建议使用绝对路径。
启动器只创建 logs/data/run，
保留已有文件和链接，不扫描算法包、不登记数据库、不重启进程。安装后批量运维按明确实例名调用 `dcpctl`。

Schema 12 规则、静态库生成和身份登记集中在 `scripts/deploy/plugin_registry.py`。预置 Model 身份保存在
`resources/db/plugin_catalog.sql`；源码目录 JSON 变更后由开发生成器更新并提交 SQL，部署不读取 JSON：

```bash
python3 scripts/generate_plugin_catalog.py
python3 scripts/generate_plugin_catalog.py --check
python3 scripts/deploy/plugin_registry.py generate --schema resources/db/plugin_schema.sql \
  --catalog resources/db/plugin_catalog.sql --output runtime/data/db/plugin.db
python3 scripts/deploy/plugin_registry.py register --database runtime/data/db/plugin.db --descriptor checked-package.json
```

register 用于显式登记或核对其他真实产物的身份；只消费 plugin_id、展示名、adapter 和必要 Model 匹配字段。
Model 导入直接匹配预置身份，不执行登记写入；实际版本来自模型包，Builtin 实际版本来自程序编译合同。

插件链路专项验证直接组合正式入口；需要全部 Debug 回归时将中间测试命令替换为 `run_tests.py debug`：

```bash
./scripts/build.sh debug
./scripts/run_tests.py debug --suite plugin_framework --suite model --suite platform \
  --regex 'plugin|model|execution|node_|task_|application|combined'
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
```

跨 Debug/Release 的完整质量检查使用 `./scripts/verify.py full`，打包使用 `./scripts/build/package.py release`。
打包机需具备 CMake、binutils（readelf/strip）及 patchelf；Ubuntu/Debian 可用
`sudo apt-get install cmake binutils patchelf` 补齐。patchelf 只在打包时为原生 `tools/sqlite3`
设置 `$ORIGIN/../lib` 的 DT_RPATH；离线时可将其放入 PATH 或 `build/package-tools/usr/bin/`。
打包入口在准备组件前检查工具，缺失时直接列出安装办法。

### 依赖版本与离线交付

Conan 版本固定于 `conan/CONAN_VERSION`（当前 2.29.1）；构建、源码缓存、CI coverage 和 Docker 共用
`scripts/build/dependencies.py prepare`，登记 brpc/1.18.0 和 Eigen 本地 recipes。该入口保留调用者的
Conan/cache/profile，不覆盖 `CONAN_HOME`。默认构建通过 `.offline-env/bootstrap.sh` 校验并恢复受控
recipe/source 闭包，自举已登记且核验精确 revision 后不重复导出；优先系统 Conan，host/build profile
按当前工具链生成，CMake 由系统准确版本提供。`DCP_USE_OFFLINE_ENV=0` 使用调用者环境。

仓库分发归档仅保存精确 recipe revision、补丁和完整源码，不含预编译库；清单及 SHA-256 与当前依赖图一起验收，使用方式及工具前置条件见 [.offline-env/README.md](../.offline-env/README.md)。`dependencies.py source-cache` 的外部缓存中转保存 `*:*`（recipe/源码及二进制），仅在匹配工具链与配置时复用二进制，不替代仓库受控分发。`BUILD_TESTING=ON` 时缺少 Python/GTest 配置失败，不缩小测试集合。容器当前命令见 docker/README.md。

protobuf 固定为 6.33.5（protoc 33.5），brpc 与 DCP 的生成代码使用同一套编译器和运行库。
Abseil 作为 protobuf 的传递依赖固定为 20260107.1，采用 PIC 静态库；其余已有编译型依赖默认保持共享。
protobuf 的公共头和生成代码仍需要 Abseil 的头与链接使用要求，沿 `protobuf::libprotobuf` 和现有协议目标传播，
不向 DCP 值目标追加 Abseil 依赖。brpc 自身的对象目标通过 `brpc_common_config` 消费同一 protobuf 目标。
静态对象可能进入多个消费者；该配置减少独立 `libabsl*.so` 部署项，不承诺只嵌入一份实现。
Abseil 许可原文保留在源码与依赖缓存，安装包不交付许可目录。升级后必须重新生成全部 Proto、重建 brpc 和正式进程，旧生成代码和二进制不能混用。

当前非测试 Conan 图有 15 个库包：根声明 12 个，传递引入 Abseil、fmt 和 ms-gsl；另有 GTest 测试依赖。
protobuf 的 CMake 工具要求只用于构建，不进入运行组件。主要引入链如下：

```text
DCP → brpc → protobuf → Abseil、zlib
           → OpenSSL → zlib
           → gflags、LevelDB、zlib
DCP → spdlog → fmt
DCP → stduuid → ms-gsl
DCP → Eigen、yaml-cpp、SQLite、nlohmann_json（另直接声明上列既有库）
```

protobuf 6.33.5 共享包还提供 `libutf8_validity.so.33.5.0`，属于同包 UTF-8 校验组件，
实际正式程序的运行闭包需要它，安装时按动态依赖收集；同包 `libutf8_range.so` 不在正式程序闭包中。
Eigen、nlohmann_json、stduuid 和 ms-gsl 是头库，没有独立运行库需要合并。

### 开发与质量约定

格式与静态分析遵循 LLVM 18 和仓库配置；单次执行、读取或安装事务的状态由所属对象维护。
行为验证按 [验证指南](verification.md) 选择消费者与边界；实现可理解性遵循 [审查标准](readability.md)。
依赖链接方式等尚未实施的建议统一在 [当前待办](work-items.md) 中评估。

## 2. 运行与源码

统一节点的开发入口：

```bash
./scripts/build.sh debug
build/debug/bin/dcp_platform --config=build/debug/generated/config/platform.yaml
python3 scripts/run_tests.py debug --suite platform
```

`platform.role` 选择 combined/control/execution。combined 同时提供 HTTP 和插件登记，
本地节点通过同一个发布入口接纳任务；control 提供 HTTP 和节点管理；execution 通过
`platform.control_endpoint` 登记，提供插件登记和执行。`platform.rpc_endpoint` 是固定
节点地址，必须可被控制节点及本机插件访问。execution 的控制地址不能指向自身。
具体插件使用 `platform_endpoint` 配置连接本机 execution/combined 的 RPC 地址，不再读取旧 worker_endpoint。
插件归属由部署配置约定，不新增同机接入校验；跨机只在 control/combined 与 execution 之间配置连接。
源码只维护 `config/platform/example.platform.yaml`，集中提供 combined、control、execution 三段完整配置，以 `---` 分隔。
构建从 combined 段生成 `build/<模式>/generated/config/platform.yaml`，安装为 `conf/platform.yaml`，插件默认连接本机 `127.0.0.1:8720`。
手动选其他角色时，从该段 `platform:` 开始复制到自己的 `platform.yaml`（安装后为 `conf/platform.yaml`），再修改部署参数；
不要直接使用包含三段的示例文件启动服务。同机分离示例的 control、execution 分别使用 8720、8721，
此时将声学配置的 `platform_endpoint` 改为 `127.0.0.1:8721`，各进程使用独立工作目录。
跨机部署将控制和执行节点的 `rpc_endpoint` 分别设为所在机器可达的网卡地址；execution 的
`control_endpoint` 指向控制机，本机插件的 `platform_endpoint` 指向本执行机。
插件使用唯一 `endpoint` 同时监听并向本机 Platform 登记服务地址，默认使用回环地址。
`platform_endpoint` 是登记请求的目标地址，不是额外的插件监听端口。endpoint 须为固定、可访问的地址，
不能使用 0.0.0.0、[::] 或端口 0；不增加仅允许回环地址的接入限制。

插件接入为 Begin → Commit 两阶段：宿主先以 endpoint、instance_id 和 attempt_id 申请目录生成的 session_id，
再携带票据提交完整声明。Begin 不发布路由，待提交会话固定 10 秒有效，受当前登记数量上限约束；
仅在待提交会话仍有效时，同 attempt 重试复用原票据且不刷新期限；过期记录删除后，
同一 attempt 可重新 Begin 获得新票据，原票据仍然无效，不永久保存 attempt 幂等历史。
未知或过期票据不能创建登记，已有有效会话不能被抢占。
同票据同声明重复提交幂等，不续租、不重置在途额度；成功激活时作废同端点的其他待提交会话。
心跳、注销及故障摘除都精确匹配当前会话，旧消息不能操作后来建立的登记。正常停止主动 Close；
崩溃后同端点新进程可能等待旧租约失效，默认从最后一次心跳起 15 秒。
失效登记及完整广告从目录删除，后续成功提交的运维快照同步移除；既有快照读者按实际尾部释放所持广告。
未真实结束调用仅保留必要实例信用，同 UUID 重登记延续未归还信用。目录不保留永久 UUID 历史，
仍存活的进程可重新完成握手；watchdog 继续只负责进程监督和启动确认，不参与登记授权。
当前模型路径、实例 YAML 发现和固定端口部署方式保持，动态端口及模型目录自动发现另行设计。

当前 HTTP 路径为 `/api/dcp/v4/`，旧 v3/v2 路由返回 404。统一执行与子调用 的公共与内部 RPC 使用统一接入版本；
VERSION 为 1.6.1；正式组件为 platform/acoustic/model，已准备 Bellhop 断面求解由 dcp_plugin_acoustic 承担。

```text
HTTP v4 -> Platform(control) -> PublishTask Platform(execution) -- ExecuteTask --> Plugin Process
combined = 同进程控制与执行组件，本地派发，执行节点直接交付准确插件实例
```

```text
src/contracts/ 公共执行、发布、任务绑定、结果与回执值合同
src/infra/     配置、日志、身份和网络基础工具
src/infra/file、crypto、storage、payload/ 独占FD、唯一SHA-256、文件事务、纯正文所有权与完整接收
src/transport/ 共同执行 codec 与任务通信
src/platform/  application、job、task、node、execution、api、projection
src/plugins/   公共 framework 作者接口、执行机制与宿主装配
plugins/acoustic/src/   插件：进程入口、运行适配和字节透传；另提供独立消费者解码器
```

`PluginHostApp` 在具体进程内组合 Runtime、监听和登记；它不创建其他插件进程。
部署由独立看门狗管理算法进程，dcpctl 提供本地运维入口；源码开发仍可显式前台运行。
systemd 只管理一个看门狗服务，Platform 不扫描、加载或启动算法。
具体加载器统一接入 Plugin 和 RPC，公共定义不携带来源分类。
安装式 Plugin SDK 入口位于 `sdk/`；公开作者接口与宿主启动入口见 [插件开发](plugin-development.md)。

## 3. 配置

配置文件只保存环境相关参数和确需用户选择的行为。除 platform.invocation_timeout 和 Model execution_timeout 外，心跳、期限、扫描周期、RPC 线程、队列、输入/结果/缓存额度、
保留期和日志滚动属于内部策略，在代码中统一维护；内部 Options 继续支持进程装配和测试注入。
构建工具链、依赖来源、安装路径及服务管理器的环境参数继续按各自入口设置，不混入进程 YAML。
Model 包元数据中的操作、ABI、编码和容量是外部算法发布合同，保持原格式。
内存压力通过现有并发、会话、队列字节和业务正文大小限制间接控制，不配置或估算进程/单任务内存。
活动许可不足时按 FIFO 排队，等待保留原期限、取消与停止语义；RSS 只供进程监督观测。
旧 YAML 内存键与其他未读取键一样忽略，相关 CLI 参数不再支持。
加载器只读取以下支持的运行字段；未读取的键直接忽略，已读取字段仍校验必填、类型和取值范围。
修改静态策略时直接修改所属代码，并执行对应行为验证；升级旧模板时删除不再读取的内部策略项。

三个角色使用同一 `dcp_platform --config=<platform.yaml>` 和 `platform` 块，日志诊断使用 logging。
默认配置由 `config/platform/example.platform.yaml` 的 combined 段生成到构建目录，安装后位于 `conf/platform.yaml`；
三种角色的统一示例同时随包安装为 `conf/example.platform.yaml`，源码不维护独立的三个角色 YAML。
选择并复制其中一个角色的完整配置段到 `platform.yaml` 后使用。运行字段如下：

| 字段 | 用途或默认值 |
|---|---|
| platform.role | combined/control/execution，默认 combined |
| platform.rpc_endpoint / control_endpoint | 本节点固定 RPC 地址；execution 指定远端控制地址 |
| platform.http_port / http.listen_address | HTTP 端口与绑定网卡，默认 8710 / 0.0.0.0 |
| platform.invocation_timeout | control/combined 的同步 HTTP / Job 总期限，单位秒，默认 1800（30 分钟），整数范围 1 至 2147483 |
| platform.allowed_plugin_endpoint_hosts | 插件发布端点的主机允许列表；空列表沿用网络端点校验 |
| logging.level / console | 诊断等级和终端输出，默认 INFO / false |

invocation_timeout 从完整正文交付业务起算，排队、调度、计算及完整结果提交共用该期限；纯 execution 不使用它。
Model 实例 YAML 可设置 execution_timeout，单位秒，默认 1800（30 分钟），整数范围同上；它控制实际执行看门狗，
排队不计时、等待子调用及恢复许可时暂停计时，到期将 Runtime 标记为故障并请求宿主停止。
两个配置省略时沿用默认值，显式零、负数、小数、null、非法类型或超范围值在启动前拒绝，修改后重启生效。
Platform 与 Model 的 --describe_config 分别输出 invocation_timeout 和 execution_timeout 的有效整数秒数。
长计算应同时配置控制节点和 Model 实例，Job 总期限覆盖预计排队、计算与结果交付，客户端和代理等待期限也应配套放宽。
导入及自动发现从原生配置摘要读取默认执行期限，并在生成的 Model YAML 中显式写入 execution_timeout: 1800。
旧配置省略该字段时采用 1800 秒，已有配置与角色/地址切换保留显式值，不在扫描时重写已有实例文件。

Platform 路径固定为 `data/cache`（控制角色的临时输入缓存）、`data/platform_runtime_v15.db`（运维投影）、
`logs/platform.log`（日志），相对安装根工作目录，不接受 YAML 路径覆盖。投影格式 15 不随 RPC 版本变化。
platform.http 仅读取 listen_address；旧 results、jobs、dispatch、tasks、registration、
node_rpc、invocation 等块及其内部策略项不读取并忽略。logging 仅读取 level/console，等级可为 DEBUG、INFO、WARN、
WARNING 或 ERROR，大小写不敏感；非法等级加载失败。日志固定每文件 50 MiB，保留 5 份归档。
stdout/stderr 单独保存到安装根 `logs/console/platform.console.log`、`logs/console/plugin-<实例名>.console.log`；
看门狗自身输出为 `logs/console/watchdog.console.log`，manual 与 systemd 使用同一路径。
受管业务进程在自身原生线程按字节采集和轮转，单文件 50 MiB、另保留五份归档，不依赖换行；看门狗异常退出不切断业务输出。manual/systemd 共用此策略。DCP 自身文件日志仍由各进程的 spdlog 管理，
Platform 默认 `logs/platform.log`，插件模板使用 `logs/plugins/<组件>/<实例名>.log`。
`logging.console` 默认 false，避免 DCP 日志同时出现在文件日志和 console 捕获文件中；显式开启用于调试。

combined/control 使用 HTTP 和节点 RPC 两个端口；execution 只监听节点 RPC，并显式配置 control_endpoint。
节点 RPC 地址须固定且可反连，控制角色的 HTTP 与 RPC 不能使用同一端口。
北向采用 brpc 1.18 原生 HTTP/1.1 普通服务注册和渐进接收；独立 Server 只登记 api 的 default_method，
DCP 按原始路径和方法分派，不使用 REST 映射，不注册内部 RPC 和内建页面。两个 Server 共享进程 bthread 调度，
代码固定的 RPC 线程数只是工作线程提示；HTTP Server 不额外增加 bthread 提示。其四个结果 IO worker 只处理有限块读取/降冷，不承担等待网络的阻塞发送。
brpc 在请求头阶段进入回调，先校验路径、方法与头，再取得入口许可并安装读取器；应用接纳不足返回 503。
计算、插件目录与详情、指标各有独立准入，默认上限为 32、4、32。计算许可覆盖同步调用。
目录、指标等已接纳的普通响应与完整结果共用 IOBuf 正文所有权，
正文和入口许可保留至 socket 写入队列最后引用释放。
北向 HTTP/1.1 默认复用连接；显式 `Connection: close` 在完整响应发送后关闭。HTTP/1.0 默认关闭。
头阶段拒绝或正文接收失败关闭连接；完整消费正文后的业务错误允许复用。默认空闲期限为 5 秒，不是计算超时。
Postman 正常链路默认复用，“03 连接模式”提供显式短连接；旧安装升级前可临时使用关闭头。

| Platform 代码固定策略 | 数值 |
|---|---:|
| 北向 HTTP 正文 / 根任务输入上限 | 4 MiB |
| 内部执行节点输入上限 | 64 MiB |
| HTTP 接纳 / 接收与处理共享预算 | 每入口组 32 / 256 MiB |
| 插件目录 profile / 响应正文上限 | 最多 256 / 16 MiB |
| 正文接收绝对期限 / 连接空闲 | 60 / 5 秒 |
| Job 记录上限 | 10000 |
| 单结果上限 | 256 MiB，继续由操作上限收紧 |
| 热结果工作集 | 最多 4 份、实际正文合计 1 GiB |
| 独立结果冷缓存 / 水位 | 8 GiB / 256 MiB |
| 结果发送窗口 / IO worker | 每响应两个 1 MiB 块 / 4 个 worker |
| 临时载荷缓存磁盘安全水位 | 256 MiB |
| 待调度数量 / 待调度输入预算 | 1024 / 256 MiB |
| 执行会话上限 / 本地载荷缓存 | 64 / 1 GiB |

声学插件实例使用独立的平坦 YAML；文件名必须与 instance_name 相同，在安装根内全局唯一。
路径相对启动工作目录；看门狗监督的所有子进程统一使用安装根。
公共部署字段为 instance_name、endpoint、platform_endpoint，
以及 logging.level/console。FastAcoustic 另外使用 max_running，
固定单操作，默认同时执行 8 个任务。Model 同样使用实例 YAML，导入时自动生成，包元数据保持独立。
声学 max_running 默认 8，要求原核 int 可表示的正整数，同时决定任务活动上限、共享求解池线程数和实例发布容量；
声线恢复按 threadId 跨步分配，每请求一次提交线程分工项；旧部署 solver_threads 不读取并忽略，请求 NumThreads 兼容忽略。
首次执行和父任务恢复共用已有活动许可及 FIFO 队列；活动不足时排队，许可释放后继续执行。
排队不启动算法看门狗，父任务等待子调用及恢复许可时暂停看门狗，绝对期限继续生效。
监督器与源码/容器启动器使用独立 POSIX 会话管理同组派生进程，RSS 只用于观测。
Model 使用包内完整操作定义；原生参数 max_running 默认继承包并发声明，显式值必须为正且只能降低并发。
输入、结果及排队容量继续来自模型包。
主动登记与节点报告携带实际实例能力，操作选择和机器并发不改写完整发布定义；节点还受代码中的输入上限约束。
公共宿主的逻辑会话上限 64，未开始执行的任务还受排队数量和字节容量限制；根输入和集合输入共用 64 MiB
逻辑输入保留上限，文件也计实际长度，这不是等量内存预留。正文按实际所有权保留到消费或发送尾部。
单次集合输入上限 64 MiB，集合窗口 4。等待 Call 时归还插件本地活动额度，继续占逻辑会话及尚未释放的输入账。

根接纳冻结所有插件的最高在线语义版本，整树复用；最高发布缺操作、容量不足或失效明确失败，不回退。
全部注册操作均可作为根入口或子调用；同插件与跨插件调用共用整树冻结发布，无需依赖授权配置。
原 `platform.task_dependencies` 配置退役，不再维护调用授权。

插件作者使用 `context.ForPlugin("example.compute").Call(operation, rawParams)`，返回 ExecutionOutcome；
集合输入为 vector<string>，大型集合使用数量、按索引准备原始字节和消费完整结果的惰性闭包。
窗口默认4，惰性重载默认StopPending。CallOptions 只控制并发窗口和失败策略；子调用统一继承父执行期限；结果采用所选实例固定操作上限，父结果上限不限制子结果。
业务自己编解码，惰性准备直接返回原始字节；准备/消费在父activity串行，取得完整结果与实际回执，
可返回业务失败；CallSummary 是 vector<CallItemSummary> 的语义别名，保留原索引并区分成功、失败和未派发。
内部调用使用本机任务 RPC，不能调用 HTTP 根队列；任务绑定必须来自当前控制绑定，
插件向本机领取一次执行权，重复 任务绑定 不重试。各任务自己的剩余期限逐跳收紧。

正式根/子调用通过绑定流推送输入、返回完整结果；中间 Platform 有界中转，不存储完整正文。
接收器按使用阶段选择驻留：正在使用和下一批可运行输入可保持内存，较远排队输入写入临时缓存；
不再用 64 KiB 阈值把大小等同于热度。块上限 1 MiB，正文按所有权移动，文件按实际长度计入磁盘缓存。
正文被算法或发送者借用时不能逐出；预取只覆盖下一批可启动并发，消费完成直接销毁不再使用的输入。
平台的临时载荷缓存默认 `data/cache`，默认声学实例为 `data/plugins/acoustic/cache`；
自定义声学实例与 Model 使用 `data/plugins/<组件>/<实例名>/cache`。
本地载荷缓存代码固定为 1 GiB。
control/combined 及插件宿主每次启动在各自缓存目录下创建一个 UUID 子目录，隔离本次进程使用的临时文件；UUID 不是任务 ID。
纯 execution 只中转流，不创建控制缓存，也不校验缓存目录和容量等专属配置；已有控制缓存保留至下次 control/combined 启动清理。
旧启动目录在确认没有进程或读取租约持有后，清理受管文件并移除空目录，含未知文件的目录保留。
缓存用完释放，不作为结果归档。同步最终结果按热席位与实际字节选择内存或独立冷缓存 data/result-cache/<generation>；
冷缓存默认 8 GiB，不预分配磁盘，独立保留 256 MiB 水位。原 data/results/ 不参与新链路。
声学 `input_snapshots/` 是为了复现问题保存的原始输入副本，独立保留 1 小时，计算不依赖这些副本。
旧 temporary_data_directory/max_temporary_data_bytes 及 max_payload_cache_size 不读取并忽略，不恢复旧任务。
FileStore 只保留临时载荷事务，不提供 SQLite 索引、TTL 或持久恢复；没有 maxReaders 下载准入额度，activeReaders 统计实际存活的 FileLease。
全量安装在旧代退出后迁移旧固定目录，冲突时保留两侧并拒绝。
控制最终结果用 JobResult 移动完整正文及本代热信用，没有下载许可或持久结果索引。
HTTP /metrics 的 payload 对象包含平台本地 cached_size、reserved_size、registered_files、active_reads。
插件跨进程统计和探针程序已移除；宿主保留收尾需要的内部交付与通信快照。

正式交付顺序为 PublishTask/ConfirmTaskBinding → 插件 ExecuteTask → 完整输入校验 → ClaimExecution → ReportTaskResult。
combined 使用本地执行入口，向插件的交付与分离执行节点一致。ConfirmTaskBinding 核对控制端已有绑定；
ClaimExecution 在完整输入后原子取得一次执行权。无 Fetch/QueryTaskOffer/FetchTaskStream 或等待领取。
ClaimExecution 响应丢失后仅查询原 taskId、插件实例和节点；只有 AUTHORIZED 允许继续同一准备任务，扣除原期限内耗时，不重新授权或执行。
普通 brpc RPC 用于控制/握手，单任务 brpc Stream 用于分块输入和结果。没有永久订阅流或 Topic 框架。
停止先关闭新交付，再取消并排空正文、结果确认和真实退出报告尾部。
调用方完整校验、提交正文后才发送结果 ACK。ACK 丢失或 ReportTaskResult 应答丢失时查询原 taskId，
RESULT_RECEIVED 允许重确认有限结果元数据，RESULT_CONFIRMED 表示已经确认；AUTHORIZED 和失联不证明交付成功，不能重投或重执行。
投递、业务终态、通信尾部和真实算法退出分别维护，迟到结果不覆盖取消或失败。

```yaml
instance_name: acoustic
endpoint: 127.0.0.1:8730
platform_endpoint: 127.0.0.1:8720
max_running: 8
logging:
  level: INFO
  console: false
```

插件静态身份库固定为 `data/db/plugin.db`，仅只读查询，不存在时明确失败且不创建。
默认 acoustic 实例缓存固定为 `data/plugins/acoustic/cache`，快照固定为 `data/plugins/acoustic/input_snapshots`；
自定义声学及 Model 缓存为 `data/plugins/<组件>/<实例名>/cache`，声学快照位于该缓存同级 input_snapshots/。
日志固定为 `logs/plugins/<组件>/<实例名>.log`。未设置 Model 实例名时，路径使用组件名 `model`。
实例名须为安全的单段目录名；所有路径相对安装根工作目录，由具体进程装配，不添加运行 UUID。
YAML 中旧 plugin_db、payload_directory、log_file、snapshot_directory 字段不读取并忽略，升级模板应删除这些无效字段；
Model 对应的三个 CLI 路径参数已经移除，传入时明确报未知参数。`--describe_config` 仍输出实际日志路径，
Platform 的描述仍输出实际 projection_path，供看门狗定位资源，不是配置入口。

Model 与声学正式入口仅保留 config、inspect、describe_config、verify。
Model 的 config 必填；inspect 只读取其中 model_dir 并从固定身份库匹配包身份，不加载库或读取部署额度。
describe_config 从同一 YAML 快照装配实例名、endpoint、platform_endpoint 和可选 max_running，
检查有效资源及发布容量；verify 进一步加载动态库检查 ABI，不要求实例名和端点。
三种检查模式互斥，普通运行由宿主校验固定 endpoint。max_running 省略继承包声明，显式值必须为正且只能降低。
旧 Model 部署 CLI 参数不再接纳；静态身份库、缓存、日志仍采用上文固定布局。
声学 inspect 不接受配置，只描述编译发布；verify 的 YAML 可配置 max_running。
endpoint 同时用于监听和登记服务地址，platform_endpoint 为登记请求目标；两者不能使用通配地址。
声学旧 listen_endpoint/advertise_endpoint 须改为 endpoint，缺少新字段时明确失败，不从旧字段回退。
Model 实例 YAML 由导入流程生成到 plugins/model/conf/<导入名>.yaml，支持按部署需要编辑。


## 4. HTTP v4 接口

所有公开插件计算统一使用单个同步接口；目录、详情、指标和探针仍完整保留。

| 接口 | 方法与行为 |
|---|---|
| `/api/dcp/v4/plugins` | GET/HEAD，在线插件目录及完整已启用操作、编码和容量定义 |
| `/api/dcp/v4/plugins/{plugin_id}` | GET/HEAD，指定插件的发布与接口定义 |
| `/api/dcp/v4/plugins/{plugin_id}/calculate` | POST，原始业务输入，同次响应直接返回完整结果 |
| `/api/dcp/v4/metrics` | GET/HEAD，平台本地资源与任务运维快照 |
| `/api/dcp/v4/status` | GET/HEAD，就绪探针；旧 `/status` 返回 404 |

旧 `/api/dcp/v4/jobs/*` 和按内部操作名拼接的 HTTP 计算地址全部返回 404。
目录与详情的 HEAD 保留元数据、无正文；calculate 只支持 POST，GET/HEAD 返回 405。

### 4.1 目录与接口定义

目录来自控制节点接收的实时执行节点报告，包含稳定 `plugin_id`、精确 `version`、
已启用操作的input_encoding、默认output_encoding、支持output_encodings以及完整独立capacity_profiles；不合并不同实例的最大容量。
每次目录或详情最多 256 个 profile，响应正文上限 16 MiB；超限返回 503，不返回部分目录。
单插件详情在聚合时按 plugin_id 筛选，其他插件不占本次 profile 数量。
聚合和 JSON 临时对象释放后，保留正文及入口许可到 socket 发送尾部。
注册操作名仍是平台与插件的合同，HTTP 调用端固定使用 calculate。
选定最高在线发布后，显式 calculate 优先，否则必须只有一个注册操作；多操作且没有
calculate 时返回 400，不按输入编码、容量或旧版本猜测默认操作。所有注册操作均参与默认选择。
已有 Model 的 model.invoke 与声学 calculate 是各自唯一操作合同，不需要为 HTTP 改写 ABI。

### 4.2 同步计算

```http
POST /api/dcp/v4/plugins/{plugin_id}/calculate
Content-Type: application/json
```

主体为原始业务字节，唯一必需正文头 Content-Type 只出现一次，支持 application/json、
application/x-protobuf、application/octet-stream、application/cbor，并须与选定操作的输入编码一致。头名不区分大小写。
不接受额外业务请求参数头，不包装 plan/task，不转 Base64 或重新序列化。声学 acoustic 别名归一为 dcp.acoustic。
平台生成内部 request_id，冻结最高在线发布并预留结果接收责任及任务元数据，随后移交输入到 Job。
正文被接管或销毁后归还 HTTP 请求字节预留；入口许可继续覆盖有界同步等待。
业务期限由 platform.invocation_timeout 指定，默认 1800 秒，从完整正文交付业务起算；等待完整结果发布和终态提交，不能在算法回调时提前成功。

成功返回 HTTP 200，Content-Type 与结果编码一致，body 直接为原始JSON/protobuf/Binary/CBOR。
不返回 202、状态/结果 URL 或 DCP-* 业务响应头。完整接收并校验后才发送成功响应头；
HTTP/1.1 用现有 ProgressiveAttachment 输出 chunked，不同时带 Content-Length；HTTP/1.0 关闭连接定界。
先结束 RPC 头部处理再启动正文生产。每响应最多两个 1 MiB 独立块，默认 32 响应合计不超过 64 MiB，
四个 IO worker 每轮处理一块或一次降冷，慢网络不占住 worker。IOBuf 只引用发送块，最后引用归还才复用；
原正文、热信用/文件读取权及入口许可保持到全部块真实释放。
HTTP 接收及持有输入受 256 MiB 共享逻辑字节容量限制，结果不重复占用 HTTP 输入容量。
结果分配前校验编码及长度，热额度不足立即冷接收；只有冷容量不足按原业务绝对期限等待，Cancel/Close 直接唤醒。
仍有未入窗口正文且连续 100 ms 没有块归还时尝试 Spill；成功先释放原热正文再退热，失败保留原资源，同一进度不重复写盘。
冷正文只按窗口读取，不整份升温。读盘失败、停止或断连中止准确原 Socket；DCP 持独立引用后 SetFailed/shutdown，fd 由 brpc 关闭。
该内部访问器存在 brpc 版本耦合，不增加依赖补丁。以上逻辑边界不承诺进程、插件或内核页缓存的 RSS 上限。
自有客户端同时支持合法长度和 chunked，并独立限制累计大小、绝对期限与业务格式完整性；截断不得解释为成功或盲目重发计算。

### 4.3 错误与取消

| 情况 | HTTP | error_code |
|---|---:|---:|
| 参数或物理输入非法、无唯一公开计算入口 | 400 | 101 |
| 插件、操作或接口路径不存在 | 404 | 102 |
| 输入编码不匹配、压缩输入 | 415 | 103 |
| 单次输入正文超限 | 413 | 104 |
| HTTP 方法不支持 | 405（保留 Allow） | 105 |
| 准入、排队、容量不足或服务暂不可用 | 503 | 201 |
| 算法返回失败、执行异常或结果不符合合同 | 500 | 301 |
| 最终传输或实例匹配失败 | 502 | 401 |
| 执行期限已到 | 504 | 402 |
| 存储或内部故障 | 500 | 501 |

失败正文统一为有限 JSON：`{"error_code":301,"error_message":"返回值 1, 错误码 301, 错误信息: 参数错误"}`，只包含顶层整数 error_code 和字符串 error_message。
error_code 为稳定三位公开错误码，不使用内部枚举序号、算法原始返回值或 HTTP 状态值代替。
Model 非成功返回时，将函数返回值、失败 JSON 中整数 error_code 及非空字符串 error_message
合并到 HTTP error_message；字段缺失或类型不符时省略对应项，非 JSON 时仅保留“返回值 N”。
上述错误码来自原算法正文，HTTP 顶层 error_code 仍为 DCP 公开错误码，不增加独立 return_code 字段。消息由执行框架限制为 4096 字节，非法或截断 UTF-8 在 HTTP 编码时替换。
空结果、容量超限、非法 JSON、执行异常等 DCP 检查失败继续使用既有 DCP 错误码和说明，不套用原算法三项格式。
头阶段、路由、探针未就绪、业务失败及结果交付失败使用同一两字段合同。
旧错误字段 code/message 已统一改为 error_code/error_message，调用方需同步更新字段读取。
不返回 error 包装、job_id/request_id、external_code/return_code、diagnostics、execution_may_continue 或追踪响应头。
成功仍为 HTTP 200 与原始结果正文，不添加 error_code 字段，也不改写正文中的业务字段。

内部仍保留 Job 的状态、执行事实和原始错误。日志关联 job_id、request_id、plugin_id，
记录任务接纳、计算开始、返回和结果接管及耗时。
日志使用普通中文文本；失败时记录原始返回码、失败原因及模型诊断，不打印完整输入、输出或附加状态 JSON。
模型标准异常的 what() 作为有界内部诊断保留；日志不记录完整输入正文。
断连或 HTTP Stop 结束等待并取消整树；逻辑取消或超时不证明算法已退出。
客户端不能仅因收到超时或通信错误就自动重提计算；实际执行槽、动态库和通信资源继续按准确退出事实排空。

### 4.4 渐进输入、存储与运维

brpc 普通服务在请求头阶段校验路由、方法、编码并取得许可；已知 Content-Length 预留声明长度，
chunked 按实际增量申请预算。正文接收绝对期限为 60 秒，持续收到数据不延长；连接空闲期限为 5 秒。
完整正文结束、读取成功且长度匹配后才建立 Job；截断、超限、接收超时或停止不提交部分正文。
北向请求正文统一不得超过 4 MiB（4,194,304 字节）；可以收紧，不能通过选项放大。
JSON/protobuf/Binary 及 Content-Length/chunked 使用同一总量限制；非计算接口继续只允许空正文。
已知长度超限在请求头阶段返回 413；读中超限终止连接，不交付部分正文或创建 Job。
Platform 与插件进程启动时将 max_body_size 统一设为 4 MiB，覆盖原先更大的框架值；协议元数据也占消息大小。
内部任务正文按 1 MiB 独立 Stream 消息传输，总输入/结果可跨多条消息；TCP 分片或 HTTP chunked
不会把一条完整消息变成多条独立消息。节点目录改用 ReportPluginsChunk，每个编码后请求最多 1 MiB，
最多 4096 实例的一份完整报告按准确节点实例、报告序号、总数及连续偏移收齐，再完整校验并一次替换目录。
客户端整份报告共用一个 rpcTimeout，不为后续块延长，不自动重试；success 表示当前块已接纳，committed 才表示完整提交。
控制端每节点最多一份、总共四份接收或提交中的报告，累计编码字节预算 512 MiB，不是进程 RSS 上限；
首次接收起固定 15 秒，后续块不延长，心跳/后续块及失租回调回收超期或旧实例的接收暂存。
提交中的正文和额度保持到目录及锁外通知尾部结束；服务销毁回收其余暂存。
旧全量上报 RPC 已退出，控制与执行节点须同步升级；空目录通过一个空 finish 块提交。

HTTP 仍保留渐进接收，以在完整正文缓冲前实施入口分组、共享字节预算与绝对接收期限。
框架普通接收的并发准入发生在完整收包之后，空闲超时会被持续读写刷新，不能替代这些约束。
渐进分支不执行普通路径的 max_body_size 累计检查，DCP 继续独立检查整个正文的 4 MiB 上限。
大于 4 MiB 的结果仍可发送；同样配置为 4 MiB 的 brpc 客户端须渐进接收并施加独立结果限额，其他 HTTP 客户端不受进程内 gflags 影响。

同步最终结果的单次接收上限为 256 MiB；接收、待交接及发送中的正文由既有并发与业务容量限制间接约束。
完整结果的正文及回执校验在 Registry 锁外准备；最终锁内复核接纳代次、当前 Pending/Running 与期限，
一次原子发布正文与成功终态，不建立中间发布状态。HTTP 只移动领取一次；取消、超时或停止不能被迟到结果覆盖。
发送完成或放弃后释放实际正文及临时冷文件，不保留一小时、不建立 SQLite 留存索引。Job 记录上限 10000，
终态元数据的清理与正文寿命分开；重启不恢复旧执行或结果，不承诺成功结果跨重启可获取。
旧 `data/results/` 及索引不参与启动和计算，现有数据保留，安装目录迁移与卸载的数据保留规则继续有效。

GET/HEAD metrics 的 tasks、delivery、payload、result_delivery 是独立采样的非权威运维快照。
tasks 包含根树、任务记录与 awaiting_execution_exit；delivery 保留投递、领取和确认事实。
metrics 不提供插件实际计算活动数；结果资源统计是独立采样的逻辑占用，不是进程内存测量。
result_delivery 的 buffered_size/entries 仍表示 Registry 尚未交接的完整结果字节与条目数；
hot_size/hot_entries、cold_size/cold_reserved_size、waiting_for_storage、sending_window_size/active_senders
分别表示热正文、冷缓存、容量等待及仍持实际块引用的发送尾部；交接后资源仍计到真实退出。dcpctl status 读取本机账本与只读投影，不用投影参与调度或证明真实退出。

## 5. 插件、身份与 Model

| 字段 | 职责 |
|---|---|
| plugin_id | 稳定实现标识，内置声学为 dcp.acoustic |
| version | 与 plugin_id 确定精确发布，同版本内容一致性由发布流程维护 |
| operation/encoding | 操作及输入输出编码；声学为 calculate，JSON → Binary |
| adapter（仅静态登记） | 具体加载适配信息，不进入公共定义和运维发现 |
| instance_name | 本机运维选择的展示名 |
| instance_id | 每次启动全新的 UUID，隔离旧响应/续租 |

作者继承 framework/api/Plugin，实现唯一同步 Plugin::Execute，返回拥有候选字节的 ExecutorOutcome，
保留原错误码和有限诊断。构造建立发布合同与安全 RAII 成员；InitializeResources 接收冻结配置，
资源由当前实体直接拥有，DrainResourcesUntil 使用宿主传来的首次绝对截止。
Main 每代创建新的完整 Plugin；初始化后不再交付独立执行器或排空闭包。
实际启用项携带完整操作与 IO 限额，发布上限只能向下配置；队列数量为零时字节字段不参与准入。
PluginRuntime 从操作定义建立输出编码和真实回执，并与取消/期限竞争提交唯一结果。
ExecutionRuntime 负责真实执行槽、队列、线程、期限和回调；PluginTaskDelivery 接收 ExecuteTask，PluginRuntimeRpc 提供准确实例的 CancelExecution 与 QueryExecutionState。
超时只结束等待，实际执行槽和动态库直到算法退出才释放。部署看门狗有限重启进程，任务与算法活动不自动恢复。

plugins/model 接收原 `model_info.json + lib/` 包，不要求改写外部元数据格式。
`function_type` 必填且非空，规范化后与静态目录的类型比较；包不需要提供目录 id。
`name/model_version/version` 保留原名称、模型和运行格式版本；`dynamic_link_lib_name` 指定 lib 内的动态库，
`calc_function_name` 指定实际导出符号，`calc_func_signature` 为 string_ref 或 cstr（缺省 string_ref）。
签名 string_ref 为 `int(const std::string&, std::string&)`；cstr 为 `int(const char*, char**)`，
cstr 输出必须可用 free 释放。可选 `success_return_codes` 为 `int` 范围内的单个整数，缺省为 `0`，
例如 `"success_return_codes": 200` 表示仅函数返回 `200` 时成功；其他返回值（包括 `0`）按执行失败处理，
原值保留在内部失败记录和服务端日志中，不加入 HTTP 失败正文。该配置不读取或改写输出 JSON 中的业务错误码，
成功结果仍须非空、符合容量限制且为合法 JSON；inspect 显示有效成功码。
外部模型可能没有协作停止检查点，不承诺强制取消。
读取包元数据并匹配静态身份，校验架构、动态库及声明符号后执行；模型导入不新增或修改静态身份。
通用 Model 接入不自动把其他 JSON 算法认作声场 protobuf；业务语义转换须独立实现并数值验收。

静态 `data/db/plugin.db` 为格式 12，只读身份解析；运行 `data/platform_runtime_v15.db` 为格式 15 单向投影。
Model 的 42 条预置目录身份已写入 `resources/db/plugin_catalog.sql`：传播 14 条、噪声 13 条、混响 15 条。
构建与安装仅使用
`plugin_schema.sql + plugin_catalog.sql` 生成或补充静态库。源码中的 `config/plugin_catalogs.json` 显式列出目录资料，
`scripts/generate_plugin_catalog.py` 在开发时读取这些 JSON 并生成 SQL；`--check` 核对已提交 SQL 与资料一致。
当前清单的 `catalogs` 数组显式列出三个同目录 JSON 文件：

```json
{"catalogs": ["PROPOGATION.json", "NOISE.json", "REVERBERATION.json"]}
```

增加来源时须先准备同目录中的权威文件并显式加入清单；文件名和归一化组合键均不得重复，不扫描其他 JSON。
噪声、混响身份分别为 `model.noise.<id>` 和 `model.reverberation.<id>`，不同类型可以使用相同数字 ID。
混响 ID 7 的外部名称按包内 `name` 对齐为 `am_reverb_p_linux_lib`，ID 10 为 `am_reverb_e_kylin_lib_IOA`；
ID 9 的 `am_reverb_p_sm_kylin_lib_IOA` 保持独立身份，不建立名称别名。
目录身份齐全只表示可匹配，实际运行仍须提供完整模型包并通过动态库加载与计算验证。
组合键 function_type + id 形成逻辑身份，保留 propogation 拼写。导入与启动在同一只读快照中按规范化类型和包名匹配 plugin 的 function_type + external_name，
取得唯一权威 model_id、plugin_id；身份缺失或歧义均拒绝，包内可选 id 只核对，不参与选择。
静态库仅有 plugin 身份表，不保存版本；实际模型版本取 `model_version`，字段缺失时使用 1.0；显式空值、null 或非法版本均拒绝，不再回退 version。去除前导 V/v 并校验后用于运行发布；version 仅描述包内运行库版本。
同一身份的新版本无需更新 SQL 或数据库，可以用不同导入名同时运行。外部名称仅用于包匹配，运行选择仍使用 plugin_id + version。
模型包的来源目录名不参与身份匹配；普通 import 根据包内 name 和 function_type 生成实例名，旧显式名称入口保留为别名；自动扫描仍以目录名作为实例名。
静态身份没有 enabled；enabled_operations 属于一次运行实例的能力策略。
worker_runtime保存准确节点身份，plugin_runtime保存插件UUID/端点/名称、完整发布与启用子集，
operation_runtime是完整操作的唯一落库表示，保存逐操作encoding和实际启用能力，不再保存种类或双写JSON。
plugin_runtime用published_max_*标明五项发布上限，用effective_max_active_executions/
effective_max_live_sessions保存实际实例值；未报告的实际队列两项为NULL，禁用操作实际IO也为NULL。
新 dcpctl 显式路径优先，否则按原生配置描述读取；无描述时优先v15，缺失依次只读回退v14/v13/v12/v11/v10 并标为 historical。v10 max_running 只表示发布上限，
实际active保持未知。整个读取使用同一只读事务。显式复用路径时，仅版本和受管标记匹配的
v7/v8/v9/v10/v11/v12/v13/v14/v15投影允许重建；未知或混合标记库保留并降级投影，路由继续使用内存权威。
执行节点的内存 PluginDirectory 是活实例/租约权威；控制节点根据在线报告的最高发布建立根冻结快照。
投影损坏或停止写入不改变调度。NodeProjection 后台合并变化并单事务对账，失败重试；
`/api/dcp/v4/metrics` 的 worker_projection.available 表示连接最近写入状态，
converged 表示当前权威变化已成功投影，两者不能互相替代。
静态身份库只接纳当前 Schema 12，不提供历史格式迁移；开发环境使用当前 SQL 基线重新建库。

## 6. 已准备 Bellhop 断面 HTTP 接口

`POST /api/dcp/v4/plugins/dcp.acoustic/calculate`，Content-Type 为 application/json。
正文直接为原 FastAcoustic 物理 JSON；一次请求对应一个水平方位，结果为兼容 TL 或本次求解的完整有效数据。
原 CalTL 负责环境、观测和业务合成。
请求Accept为application/cbor，成功Content-Type为application/cbor 并带 Vary: Accept。
声学Accept缺失或为*/*时默认CBOR；允许首尾空白及媒体类型大小写差异。空值、多值、q或其他参数、其他通配、未知或操作不支持的媒体类型返回406。声学只支持application/cbor；正文自带profile、实际shape及状态，使用RFC8746 typed arrays和4096条命名列块，不再依赖请求网格解码。
显式请求 Accept: application/json 返回 406，不进入声学执行；输入、错误正文和 Model 的 JSON 能力不变。
3×5单频TL数值载荷为120B，另有CBOR元数据，具体见[协议说明](prepared-field-protocol.md)。完整坐标按ResultParts显式选择。
一次同步 POST 直接返回完整所选结果，失败使用第4节错误合同，不提供状态/下载/取消接口或业务响应头。
语法或原核明确的参数错误在同次响应返回400；原算法执行失败沿现有失败合同报告，完整发布后的200才表示交付成功。
FastAcousticPlugin 直接拥有本代常驻 ThreadPool，解析一次 JSON 后将线程配额、结果额度和同步检查点交给算法 FastAcousticCbor，
移动交付其完整CBOR正文；参数合法性由调用端与原核负责，插件不增加物理字段校验。

普通消费者与部署示例在源码仓库 plugins/acoustic/examples/FastAcoustic，不依赖 DCP 库或 protobuf，也没有独立 SDK。
仓库完整结果科学测试链接算法output与独立reader；FullReference仅链接output 生成参考字节，均不依赖宿主或 Plugin API。
SSP.AttnUnit沿原核解析，已知字符串为dB/m/kHz、Params_Lose、dB/m、Nepers/m、Quality_Factor、dB/lambda。
未知字符串仍沿原核回退为dB/lambda，省略字段保留默认值；明确的JSON类型错误返回参数错误。
本次不新增单位预校验或修改科学行为。独立消费者应验证完整长度与形状后再交付数据。
Global 新内存 FastAcoustic 重载与方位共享窗口尚未接入正式调用，见 [当前待办](work-items.md)。
插件支持 Coherent/Incoherent/SemiCoherent TL、垂直阵与粗糙海面；RAM/KRAKENC 留在原调用端。
RunType 省略时采用 Coherent；单频 C/I/S 默认 tl，多频默认 broadband_intensity；混响场默认 tl 与 events。
Ray/LightRay 默认 rays，ReverbRay/HfmReverb 默认 events；Arrivals/EigenRay/EigenArrivals 返回对应主要结果。
ResultParts 为非空无重复字符串数组，作为完整返回集合替换默认；不支持的组合、错误类型及旧 ResultFormat 均返回 400。
声学固定记录、索引、单位与原核未留存信息详见协议说明；正式 Global/Scjs 未切换。
物理边界选项沿原解析器及算法行为；调用者保证选择有效参数，DCP 不再额外预校验 Surface LinearLong。
Bottom 的 LinearLong 继续支持分段 Geo 参数。
旧声学业务协议、solve_section 和 plan+task/PB 正文不进入新操作；当前 HTTP calculate 使用原始物理 JSON。

实例模板 plugins/acoustic/conf/example.yaml 仅暴露 instance_name、endpoint、platform_endpoint、
max_running（默认8，无8硬上限），以及可选 logging.level/console 诊断选择。
单操作、执行120s/停止5s、输入/队列传输容量及快照开启/队列64MiB/磁盘1GiB/保留1h
都在代码中定义，不接受 YAML/CLI 覆盖。删除旧 enabled_operations、除 max_running 外的 max_*、rpc_threads、solver_work_size、
期限、路径和 snapshot.* 键；未读取的键不改变代码中的固定策略。
datasets、case_timeout、calculation_result_memory_size 已移除；外部 Model 的包声明和部署合同维持原行为。
快照保存原JSON正文，异步失败只告警；request_id可用于查找插件计时与对应快照。
有界 JSON 解析和 JSON/protobuf/Binary 正文快照由公共插件框架提供，物理字段与声学结果 仍归 FastAcoustic。

输入上限60MiB、结果256MiB，无单独TL值数量上限；JSON 一次解析并保留 64 层嵌套边界，不估算 DOM 和原核工作空间。
HTTP 单正文应用上限 4 MiB、接收预留与 DCP 正文处理预算 256 MiB；brpc/socket 缓冲不在该预算内。
平台待调度数量默认 1024、输入预算 256 MiB，实际执行容量由节点与实例准入决定。
插件计时包括input_parse_ms、solve_ms、result_encode_ms、total_ms与实际线程数。
solve_ms、result_encode_ms 和实际线程数直接取自算法阶段统计，失败时同样记录已完成和当前阶段。
客户端 HTTP 耗时包含服务端等待，性能结论须注明端到端或插件内部计时口径。

## 7. 发布包、安装与控制

运行包的安装器、`dcpctl` 和看门狗支持 Python 3.7.9 及以上版本。systemd 服务固定使用安装时的
Python 绝对路径，不要求其默认 PATH 中的 `python3` 与登录终端一致。

```bash
python3 scripts/build/package.py release
# 省略模式也使用 release，旧 platform/plugin 分包入口不再接受
```

唯一产物位于 build/dist，形如 `dcp-1.6.1-linux-x86_64-release.tar.gz`，同时生成 SHA-256 文件。
格式 4 的根索引 `package.json` 独占构建信息和完整文件清单，包括文件摘要、权限与相对链接，
并保存 platform/acoustic/model 三个组件索引。安装检查组件归属和共享资产一致性，不核对源包文件或组件清单摘要；
允许现场修改脚本，解包目录内的备份、说明等未登记文件不参与安装。源清单的摘要可缺失或过期，
已安装文件的摘要根据实际内容建立，用于内容比较和卸载时识别本地改动。归档 `.sha256` 只供手动核验传输完整性。
格式 2 的 `manifests/{platform,acoustic,model}.json` 仅保存组件名、所需文件的路径字符串列表及必要插件定位、登记字段，
从根索引取得构建信息和文件校验信息。框架正文保存在 `bin/`、`lib/`、`tools/`、`conf/`、`share/` 下，
插件程序、配置和 Model 包位于 `plugins/<组件>/`，运行数据位于 `data/plugins/<组件>/`，
DCP 日志位于 `logs/plugins/<组件>/`；预置目录 SQL 位于 `share/dcp/`。
公共部署工具和运行库只保留一份，不另外交付构建元数据文件，也不携带用户环境数据。
安装器兼容旧格式 2/3 的全量包；安装后的组件清单仅记录组件名、实际文件归属与插件定位，
不保存 build、registration 或 ABI 信息。
内置 acoustic 的发布版本直接使用工程 VERSION，Model 使用模型包提供的版本。
重复安装相同身份幂等，已有静态身份保留；版本随实际程序或包提供，不写入身份库。
`lib/` 仅包含正式程序和随包运维工具所需的运行依赖闭包，实体库权限为 `0755`，保留真实版本文件、运行必需的
SONAME 相对软链接与 RPATH；例如 `libfmt.so.10 -> libfmt.so.10.2.1`，仅有一份正文，不补开发链接使用的无版本
别名。依赖闭包包含由 CMake 实际选定的编译器查询得到的 `libstdc++.so.6` 和 `libgcc_s.so.1`，避免目标系统的旧 C++ 运行库缺少 GLIBCXX/CXXABI 版本。
glibc、动态加载器及其配套系统库继续使用目标系统版本，构建环境须满足目标系统的 glibc 基线；不替换系统库。
打包前逐个校验 ELF 所需的 GLIBCXX/CXXABI 版本；随包标准库不能提供时直接拒绝生成包，提示统一工具链重建。
不要求配置全局 LD_LIBRARY_PATH。包内 `tools/sqlite3` 是 Conan 受控依赖提供的原生 CLI，
通过 `$ORIGIN/../lib` 的 DT_RPATH 与正式程序共用唯一的 `lib/libsqlite3.so`，用于生产环境数据库查询。
运行包保留 `conf/platform.yaml`、`conf/example.platform.yaml`、声学实例模板，以及初装、组件重装所需的 Schema/catalog SQL；
不交付目录 JSON 或 Model 实例模板。声学源码模板为 `plugins/acoustic/config/example.yaml`，
包内为 `plugins/acoustic/conf/example.yaml`；模板不计入实例，实例使用 `acoustic.yaml` 等唯一名称。
声学已有 `plugin.yaml` 仍按旧模板兼容处理。
角色示例统一保存在 `conf/example.platform.yaml`，不再分别交付 control.yaml/execution.yaml。
手动选择配置时，先停止当前节点，将所需角色段复制到 `conf/platform.yaml` 后修改并校验，再启动；
通过 `dcpctl role set` 选择角色会使用原生配置工具自动修改并校验同一份 `conf/platform.yaml`，
按停止/提交/启动顺序切换，不另外生成 control.yaml 或 execution.yaml。
开发文档、plugins/acoustic/examples/FastAcoustic、外部原核维护源码与修改清单 和旧数据库迁移工具/数据保留在源码仓库。
安装包不交付 `share/licenses/`，源码与依赖缓存中的许可原文保留。
Release 对安装副本移除非必需符号，Debug 保留调试信息；不修改构建产物或 Conan 缓存。
打包需要 `patchelf`，支持 PATH 中的工具或工作区 `build/package-tools/usr/bin/patchelf` 缓存；
该工具仅用于安装副本的 ELF 路径处理，不进入安装包，也不修改宿主系统。
打包默认显示组件进度和唯一资产数量、归档大小，逐文件详情见 `build/<mode>/package-install-<component>.log`；
失败时显示日志位置和错误尾部。
声学插件登记元数据由安装副本的 `--inspect` 提取；输出与退出码保存到
`build/<mode>/package-inspect-acoustic.log`，失败时显示标准错误尾部，便于定位动态库或符号加载问题。
正式程序将 `libbrpc.so` 放在直接动态依赖的前部，保证其 pthread hook 可通过 `RTLD_NEXT`
查找真实函数；打包同时检查它必须先于 `libpthread.so.0`，不依赖生产环境设置 `LD_PRELOAD`。
目标平台以 CMAKE_SYSTEM_PROCESSOR 为准；目前实际验收环境为 Linux x86_64/GCC 15.2。

从解包目录安装，`--prefix` 是安装父目录，默认 `/opt`；实际安装到其下的 `dcp/`，
例如 `--prefix /custom` 对应 `/custom/dcp`：

```bash
sudo ./install.sh --prefix /opt
dcpctl watchdog status
dcpctl role show
dcpctl plugin verify acoustic
dcpctl status all --format=json
/opt/dcp/tools/sqlite3 -readonly /opt/dcp/data/db/plugin.db '.tables'
# 默认只安装；完成角色和地址配置后分别启动与开启自启
sudo dcpctl role set combined
sudo dcpctl start
sudo dcpctl autostart enable
# sudo dcpctl autostart disable
# dcpctl autostart status
```

根 `install.sh` 是唯一安装入口；安装后的卸载、启停、组件维护和实例管理使用 `bin/dcpctl`。
root 默认创建 `/usr/local/bin/dcpctl -> <实际安装根>/bin/dcpctl`，非 root 默认创建 `~/.local/bin/dcpctl`，
可用 `--command-dir <目录>` 定制入口位置。已有其他程序或指向其他安装根的入口会触发冲突错误，升级沿用已有入口。
`dcpctl` 解析自身软链接以定位实际安装根，入口目录位于 PATH 时可直接调用。
运行包不再提供 `uninstall.sh`、`bin/start.sh`、`bin/stop.sh` 或 `register-plugin.py` 等重复入口。
生产数据库查看使用 `tools/sqlite3 -readonly <数据库路径>`；实时实例与租约仍以 PluginDirectory 为准，
`data/platform_runtime_v15.db` 只提供非权威运维投影。

`bin/dcpctl` 同时承载交互命令和 `watchdog run` 前台监督入口，systemd 与 manual 使用同一装配。
`tools/` 保存安装和运维命令共用的实现模块：

| 文件 | 职责 |
|---|---|
| component_manager.py | 文件、共享资产、系统服务与组件清单事务 |
| model_import.py | Model 包发现、静态身份核对、监听端口分配与原子导入 |
| plugin_transfer.py | 独立插件迁移包、安全 TAR 展开、结果清单及批量来源发现 |
| deployment_state.py | 安装意图、资产访问与 PID 身份的共享规则；各持久结构保持独立 |
| plugin_registry.py | 预置 SQL 身份目录初始化、静态目录校验与身份登记 |
| cli_render.py | dcpctl 人类可读输出、终端表格、投影视图与错误渲染 |
| process_control.py | 命令/配置/状态处理、部署维护编排与看门狗装配 |
| watchdog.py | 常驻进程监督、本地 IPC、退出回收与有限重启；配置和维护行为由装配注入 |
| process_groups.py | 独立 POSIX 会话、RSS 观测和退出清理 |
| python_compat.py | Python 3.7 标准库兼容操作 |
| console_log.py | 有界 console 字节流写入与轮转 |
| managed_process.py / dcp_process_signal | 代次记录、原生管理、scope、接管观察与 pidfd 安全强杀 |
| maintenance.py | 跨重启的配置及组件维护事务 |

安装树的配置、数据、日志、管理 JSON 和静态数据库支持稳定软链接；JSON/数据库更新真实目标并保留链接，锁文件保持实体。
旧运行目录经过或包含链接时保留原位，不自动搬动链接目标。清除安装根不跟随链接删除外部数据。
Model 导入和自动发现允许包内有效链接，拒绝断链、循环和包外目标；导入副本保留链接并将脚本、动态库实体设置为 0755。
发布包及安装树的 Python/Bash 脚本、程序和动态库实体统一 0755，普通配置/JSON/SQL 为 0644。
安装入口与 dcpctl 统一选择 Python：默认 PATH 中的 python3，可选 DCP_PYTHON；systemd 记录安装时解释器绝对路径。

首次默认安装全部组件、生成 combined 配置及 acoustic 启用意图；安装不占用端口，显式启动时检查端口冲突。
Model 宿主已安装但未导入实际模型时显示待导入，不启动空实例。默认安装使用 manual，仅发布文件、配置和启用意图，
不启动进程、不注册或开启自启；配置角色后显式 start。autostart enable/disable/status 独立控制开机自启，不改变当前进程。
显式 systemd 启动及自启设置要求 root 和可用的 systemd，注册唯一 dcp-watchdog.service；manual 不查询宿主系统服务。
安装前实际准备命令入口，入口创建失败不停止旧进程、不写安装树；失败时恢复本次入口预留。
监督器为各实例建立独立 POSIX 会话，以 PID/启动 tick 核对本代主进程，按会话及进程组识别派生进程。
manual 安装、源码运行与离线 verify 均可由普通用户执行，无需委派目录、内存控制器或系统内存策略。
运行状态 resources 展示进程组号、成员 PID 与同组 RSS；RSS 仅供观测，不用于触发重启。
受监督进程不得自行脱离会话；正常停止及异常退出保留真实排空和有限重启合同。
多台默认 combined 各自管理任务，连接到当前集群需要显式配置 execution 及控制节点地址。

| 操作 | 命令及含义 |
|---|---|
| 项目监督 | `dcpctl watchdog start/stop/restart/status` |
| 角色配置 | `dcpctl role show`；`dcpctl role set combined/control/execution` |
| 地址配置 | role set 支持 `--rpc-endpoint`、`--http-port`；execution 必须提供 `--control-endpoint` |
| 组件重装 | `dcpctl plugin install acoustic/model --source <全量包解包目录>` |
| 组件卸载 | `dcpctl plugin uninstall acoustic/model` |
| 整套卸载 | `sudo dcpctl uninstall` 保留配置、数据库和用户文件；`sudo dcpctl uninstall --purge` 删除整个经验证的安装根 |
| 持久启用意图 | `dcpctl plugin enable/disable <instance_name>` |
| 当前启停 | `dcpctl start/stop/restart platform`、`plugin <instance_name>` 或 `all`；不修改持久意图 |
| 状态 | `dcpctl plugin list`、`dcpctl status all --format=json` |

命令默认面向终端用户：查询输出中文摘要及表格，操作输出简短反馈。脚本显式添加 `--format json`，
沿用既有 JSON 成功结果字段与层级；stdout 只有一个完整结果，底层提示、告警及错误使用 stderr。
格式不依据 TTY 自动切换。查询 `status`、`watchdog status`、`plugin list`、`role show` 可加 `--verbose`；
JSON 始终完整，不受详细模式影响。`watchdog run` 使用守护进程日志，不接受展示选项。

实例表各列为“实例名、组件、插件 ID、启用、状态、PID”，同插件多实例分别显示，不合并为 model 一行。
声学插件 ID 由原生只读配置描述提供；Model 由原生 inspect 读取包并匹配静态目录取得身份，
不猜测实例名或使用非权威投影替代。
无法描述时显示未知及原因，Platform 的插件 ID 为 `-`。按实际终端显示宽度排版，文本左对齐、PID 右对齐，
列间固定两空格，完整保留长身份，路径和错误移到表外。详细模式增加配置、地址、启动额度及退出码等已有信息。
监督器是否在线与项目是否运行分别表达；离线时不把未知状态或缺省额度当作运行事实。
CLI/IPC JSON 保留原字段与层级；没有对应监督器快照时，插件列表的 phase 为 unknown，pid、
starts_in_window、remaining_start_budget 和 budget_exhausted 为 null。有实际快照时保留 stopped、0、false。
表格逐字段显示同一来源的值，未知额度显示“未知”；可信 PID 诊断只能补充进程事实，不能补造并发或队列状态。
启用/禁用只原子修改目标实例；提交成功后，启动或恢复失败仅还原该实例的原启用值，保留其他实例、
端口和安装字段的当前值。首次写入失败不执行回滚写入，临时运行意图与持久启用继续分别维护。

看门狗在线时，本机普通用户可执行 `status`、`watchdog status`、`plugin list` 和 `role show`。
完整状态和展示信息由看门狗读取，安装状态与 PID 文件保持原权限；`--runtime-db` 路径只按调用用户权限读取。
离线查询仍遵循文件权限。启停、扫描、验证、导入、配置及卸载只允许 root 或看门狗所属用户；
服务端以 SO_PEERCRED 核验身份，权限不足给出对应 sudo 命令，不自动提权、不绕过 IPC。
新权限合同需要升级工具并重启看门狗，不能只给旧 socket 放宽文件权限。
运行错误退出 1、参数错误退出 2。依赖默认 JSON 的脚本须显式加格式参数；各操作文本及用法见部署 README。

control 保留实例启用偏好但不运行本机插件；切回 combined/execution 后按偏好恢复。
role set 使用现有 yaml-cpp 配置读取及校验生成候选；在线时先暂停重启并停止旧代，真实退出后原子提交并启动。
停止失败不修改配置，新角色启动失败恢复旧配置和启用集合并尝试恢复旧部署；已取消任务不恢复。
本机 RPC 地址修改同步更新原本绑定该地址的声学实例，显式连接其他节点的配置保留；
Model 每次启动从当前节点配置取得 Platform 地址，无需同步实例配置或改写模型包。离线修改下次启动生效。

全量升级先停止旧看门狗和子进程，再更新共享工具和现存组件；保留角色、禁用及显式卸载，不自动补装。
未指定 --service-manager 时升级沿用已有管理方式；显式 systemd→manual 只停用属于当前安装根的看门狗服务。
组件定向维护由在线看门狗暂停对应实例重启，确认实际退出后提交文件事务；离线仍检查遗留受管进程。
重装必须显式提供完整包 source，仍检查目标系统、架构和实际共享文件冲突，不绑定原包摘要、版本或构建模式，
不自动下载或缓存完整包。
安装后的 `manifests/<组件>.json` 记录实际文件所有者、文件校验信息和插件定位；源包构建与登记信息用于安装校验，
不重复存入已安装清单。`.dcp-installation.json` 保存全量安装标记、服务管理方式、启用/卸载意图，
不保存原包摘要、模型身份或端口副本；旧状态的包摘要在读取时转换为安装标记，下次保存时移除。
Model 的部署选择只保存在实例 YAML，不能写入外部模型包。
文件、清单、静态登记及管理意图采用同一可回滚事务；共享资产变化要求全部既有所有者参与且内容/权限一致。
维护事务使用 .dcp-lifecycle.lock，客户端不持该锁等待看门狗 IPC。
配置保留，新模板写 `.new`；手工修改的自有文件保留。数据库、环境数据、模型、日志和 run 均保留。
旧安装升级时，将旧 `config_root` 下的实例 YAML 原文复制到新的插件配置目录，并纳入安装回滚；
新旧位置已有同名且正文不同的配置时拒绝覆盖。旧目录和配置正文保留；旧的固定路径字段不再读取，
统一使用上述安装布局。已知默认布局在旧代真实退出并取得生命周期锁后，由安装器迁移：

| 旧目录 | 当前目录 |
|---|---|
| db/ | data/db/ |
| result/ | data/results/ |
| plugins/<组件>/data/ | data/plugins/<组件>/ |
| plugins/<组件>/logs/ | logs/plugins/<组件>/ |
| log/ | logs/console/ |

SQLite 主库及 sidecar 随目录整体移动；默认声学旧实例下的 cache/、input_snapshots/ 再折叠到 data/plugins/acoustic/。
新旧路径同时存在或源类型不符时拒绝覆盖；路径或目录树含链接时跳过该项并保留原位，现场须人工核对。
表中目录连同内部内容整体迁移，未列入映射的路径不自动搬运。
安装失败逆序恢复已移动的目录，目录升级后仍不恢复旧任务。
程序、宿主及部署工具应配套更新。Model 使用 plugins/model/conf/<实例名>.yaml，
包含 model_dir、地址和实例名；导入和自动发现不生成资源额度。
安装器保留旧配置并写新模板 .new，不从旧 model_resources/model_ports 生成运行参数。
内置登记事务不改变其他逻辑插件或管理员停用状态；发布按逻辑身份与版本登记，同版本内容一致性由发布流程维护。

整套卸载的两种方式按需选择一条：

```bash
sudo dcpctl uninstall
sudo dcpctl uninstall --purge
```

`dcpctl plugin uninstall acoustic/model` 只删除指定组件，并维护其卸载意图及共享文件归属；整套 `uninstall`
先停止看门狗和全部受管进程，停止失败不继续删除。停止后取消属于本安装根的 systemd 自启、删除其服务定义和
指向本安装根的命令软链接，再删除所有组件清单中未修改的程序、共享库及工具。默认保留
`conf/`、`db/`、`data/`、`result/`、`log/`、`logs/`、`run/`、旧 `models/`，
以及插件内的 conf/data/logs/models 等配置数据目录、改动过的受管文件和未登记文件；
删除安装清单及安装状态，生命周期锁与看门狗单例锁可能保留为空文件。默认卸载后可重装并继续使用保留的配置与数据库。
`--purge` 显式连同保留内容删除整个经验证的安装根，不跟随内部软链接删除根外目标。服务与命令入口均执行
归属检查，保护其他安装；命令不进行交互确认，也不另设 `uninstall.sh`。旧已安装程序没有此命令，须先用新包升级。
清除会先隔离旧安装根；后续磁盘清理失败返回非零并给出残留目录，此时已停机卸载，不回滚，也不影响同路径的新安装。

看门狗在现有启用实例完成启动后立即扫描一次 `plugins/model/models/`，之后每轮结束等待 **30 秒**再扫描。
周期是 `scripts/deploy/watchdog.py` 中的 `kModelScanInterval` 固定策略，不属于实例 YAML 配置。
`dcpctl plugin scan` 可以立即执行同一轮扫描；`--format=json` 返回 `instances`（新发现并启用的实例名）
和 `errors`（逐包失败原因）。命令完成表示配置和启用意图已发布，实际加载及登记仍由看门狗异步监督；
可通过 `dcpctl status plugins` 确认就绪状态，状态同时保留最近一次扫描错误。

自动发现仅处理非隐藏的直接子目录，每个目录须是完整的 `model_info.json + lib/` 包，目录名作为实例名。
先通过正式宿主匹配静态身份、检查容量与动态库 ABI，再生成同名实例 YAML、分配独立端口并持久启用；
不复制或改写包元数据和库正文、不写静态身份库，按交付规则设置脚本和动态库执行权限，使用 Model 默认额度。缺失或歧义身份、坏包、非法实例名、断链/循环/包外链接及
跨组件重名按包报错，其他包继续扫描；修复后可等待下次周期或立即执行 `plugin scan`。
建议先复制到隐藏暂存目录，完整后原子改名为正式目录，避免扫描到复制中的包。

已有实例 YAML 的配置、端口及启用/禁用意图均保留，重复扫描不重新加载、不重置失败重试额度。
显式 `plugin import` 仍不自动启用。删除或替换已配置的包不会自动卸载或热替换运行中的动态库；
应先用既有停机命令完成维护。项目停止时只发现和保存意图，control 角色只配置实例；
恢复项目或切换到执行角色后才按启用意图启动，Platform 自身不扫描或加载算法。

### 插件包导入导出

`plugin import/export` 仅支持 Model 算法包迁移，目标须已安装 DCP 及 Model 宿主。
内置 acoustic 继续通过 DCP 全量包和既有组件 install/uninstall、启停流程管理；
显式导出声学实例或导入声学迁移归档均明确拒绝，不导入声学程序或实例配置。
每个所选实例生成一个独立压缩包，不合并成批量大包，也不因模型相同而去重。停止或禁用但配置有效的实例可以导出。

```bash
dcpctl plugin export am_bellhop_kylin_lib_ioa_propogation
dcpctl plugin export instance_a instance_b
dcpctl plugin export --all
dcpctl plugin export --all --type model
dcpctl plugin export --all --output-dir /mnt/backup
dcpctl plugin import /path/to/plugin.tar.gz
dcpctl plugin import /path/to/export-directory
```


`export --all` 只选择已配置的 Model 实例；`--type model` 保留为兼容写法，省略时行为相同。
`--type acoustic` 不接纳。
`--type` 仅适用于 `plugin export --all`，不能与显式实例名混用；没有匹配实例时明确报错，不创建导出目录。
export 必须指定实例或 --all，两者不能混用。默认在实际安装根的 exports/ 下排他创建
`dcp_plugins_YYYYMMDD_HHMMSS_微秒/`；`--output-dir` 只改变父目录。默认及 JSON 输出均报告最终绝对路径。
每包文件名为 `dcp_plugin_model_<实例名>_v<发布版本>.tar.gz`，包描述的 type 固定为 model。
同目录 `export_result.json` 的 `requested_instances` 保存完整选择，`finished` 表示整轮已处理结束，
`completed` 表示已结束且无失败；中断时两者均为 false，已经发布的成功包仍可独立或按目录导入。
清单记录成功包和失败项；一项失败保留同批其他成功包，并返回非零退出码。
归档先完整写入临时文件再发布，不覆盖既有文件。exports/ 不纳入组件受管文件，升级和普通卸载保留；
整根 --purge 按既有规则删除，根外导出目录不参与卸载。

每包的 `plugin.json` 保存格式版本、type、plugin_id、version、`source_instance_name`、`compatibility` 和文件清单。
导入从包内描述核对 Model 类型及身份，不依赖文件名。保存原 model_info.json、lib/、脚本及配套资源。
源实例名和兼容摘要仅用于追溯，不迁移源端口、Platform 地址、实例 YAML、启用意图、数据库、缓存或日志。
Model 的 `--describe_config` 同时返回实际包目录 `model_dir` 的绝对规范路径，供导出工具定位正文。
`runtime_compatibility` 是原生只读摘要，包含 dcp_version、rpc_version、system、arch，由 CMake 的唯一版本来源生成；
原生配置描述以及插件 inspect 提供该摘要，不从压缩包文件名或已安装清单猜测版本。

普通 Model 导入不要求填写名称，基础名为 `name小写_function_type小写`，例如 am_bellhop_kylin_lib_ioa_propogation。
名称沿用安全字符及长度规则并预留 _15 空间，非法或过长时报错，不静默改写。
原格式 Model 目录和单包 TAR/TAR.GZ/TGZ 仍可导入。旧命令 dcpctl plugin import <别名> --source <目录> 保留，
指定名称按原值使用，重名时报冲突。新实例使用独立配置、空闲固定端口及目标默认部署参数，不自动启用或启动。

同一逻辑插件已经存在时，先列出已有实例，再由客户端提示“是否再次导入？[y/n]”；
y 确认后从基础名、_01 到 _15 按顺序选择空位，n 跳过当前包，空输入重新询问。EOF 或无法交互时不创建重复实例；
无人值守可显式使用 `--yes`。每个 plugin_id 当前最多保留 16 份，跨版本、停止、禁用和旧别名均计入；
达到上限直接拒绝新增，存量不删除、不重命名，删除后可复用空位。无法可靠读取的现有配置不能漏计。
自动发现新增实例执行同一上限检查，已有实例保持原样。

目录批量导入按 `export_result.json` 只接纳已完成包；其他来源目录仅按稳定顺序检查直接子项，不递归遍历。
每包独立提交，成功项不因后续失败回退；拒绝确认记为跳过，真实失败返回非零。结果保留来源及实际实例名，重复模型条目不会相互覆盖。
TAR 展开拒绝路径穿越、重名成员、链接父目录、硬链接和特殊文件；只接纳有效包内链接，导出时转为相对链接。
原包元数据及静态身份库不改写，ABI 校验在独立 POSIX 会话完成并清理同组派生进程。

确认输入发生在客户端且不持维护锁；提交端在生命周期锁内重新统计、选择名称、复核身份及分配端口，
防止并发导入或扫描重名、超限。Model 的包与配置仍由现有持久事务同时发布，
prepared 恢复撤销本次对象，committed 保留；新目录按设备/inode 核对归属，未知替换对象保留。
半发布包不能被自动扫描启用，暂存由服务端持有至事务落定，客户端退出不提前清理服务端仍使用的资源。

`dcpctl status all --format=json` 在线提供 watchdog 状态与 children 的 phase/pid/starts_in_window/error，
plugins 独立报告组件安装和实例 enabled；离线可通过本地记录、配置和只读投影提供进程诊断。
配置端点和投影不代替实际进程状态；投影里有能力不等于本机进程运行，也不证明实时租约仍有效。
看门狗自建进程持有真实子进程句柄；接管非子进程通过核验身份持续观察，未知退出码为 null。先等待 Platform 本次原生就绪，再启动允许的实例；插件需完成首次登记后就绪。
单阶段最多 60 秒、首次项目总期限 120 秒，完成后向 systemd 发送 READY。每个进程异常退出后间隔 3 秒，
300 秒内包括首次启动最多尝试三次，耗尽后锁存失败，窗口过去也不重试，显式 restart 重置对应额度。
普通 start、watchdog restart 与维护均保留预算及耗尽锁存，跨 boot 仅丢弃单调时间值；显式业务 restart 只重置选定实例一次。
有效持久状态即属恢复，即使无活进程且预算耗尽，监督器仍可 degraded 在线查询和接受 restart；在线不表示业务全部就绪。
Platform 异常退出先收敛旧插件，再启动新平台和启用实例；旧任务不重放，不增加运行中健康探测。

项目 stop 先通知 Platform 关闭准入并取消任务，再通知插件并等待真实退出和通信尾部，监督器继续在线。
watchdog stop/restart 或监督器正常关停先排空项目，再退出监督器；异常退出保留业务，后继核验接管。
正常停止通过本代原生控制端口进入 SIGTERM 流程，stop/restart 的 --timeout 按秒接收；
manual 期限届满通过 pidfd 核验并强杀本代成员，能力不可用则保留记录、明确停止未完成，不用裸 PID 强杀。
systemd 受管业务在授权初始化前进入本代独立 transient scope，服务异常退出不结束 scope；正常停止钩子按持久意图收尾。
主进程退出后继续核对同组派生进程，全部实际退出后才回收代次；不会向其他实例或看门狗发送清理信号。
正常维护停止不自动重启。
插件宿主自身超期以退出码 2 失败退出。唯一服务使用 root、Type=notify、KillMode=mixed，
TimeoutStartSec=150、TimeoutStopSec=90；看门狗自身为 Restart=on-failure，3 秒间隔、300 秒最多三次启动。
systemd 继续提供服务自身的最终退出收尾；manual 使用同样的每代业务收尾，但不提供对看门狗自身的外层恢复。
安装及升级完成后均不自动启动；显式 start 的失败保留诊断并执行原有退出收尾。
完整停止与故障政策见 [部署说明](../scripts/deploy/README.md)；真实 systemd 验收在隔离容器执行，不操作宿主服务。

### 运行状态与启动确认

集群当前采用一个具有控制能力的 control 或 combined 节点，其余为 execution；combined 保留正式集群能力。
每个节点固定使用安装根下 data/platform_runtime_v15.db，不使用独立 plugin_runtime.db。
控制端库的 cluster 范围保存节点报告汇总，执行端库的 local 范围保存本机实时目录；combined 同时保存两者。
这些记录仅供运维展示及启动确认，调度始终读取内存目录，不共享或远程访问 SQLite 文件。

--describe_config 输出解析后的绝对 projection_path。watchdog 在工作线程用只读事务读取该路径，每 100ms 采样；
同一次启动的并发插件共享快照，100ms SQLite busy_timeout 不阻塞事件循环。Platform 的 PID/start_ticks、
ready=1 和 5 秒内的新鲜提交共同确认平台就绪；插件再匹配 local 的 process_id/process_start_ticks、节点归属、
端点及名称，并在成功交付前复核双方进程未退出。缺失或无法读取时重试到原期限，失败后回收本次进程。
服务自行生成业务 UUID；没有初始身份注入或 DCP_INSTANCE_ID 启动协议。
start_ticks 为 Linux /proc/pid/stat 第 22 字段的原始时钟 tick，不转换为毫秒或墙钟时间。
插件与其 watchdog 必须处于同一本机 PID 命名空间；远端 PID 只在其所属节点内有意义。
登记 RPC 的 process_id/process_start_ticks 为 0/0 表示未知，部分值或溢出值拒绝。
运行投影格式 15 的插件进程字段及元数据 owner_start_ticks 可表达未知身份；未知身份不会满足启动确认。
升级须配套更新正式程序和部署工具，旧格式 10 至 13 只读标为 historical，不能用于启动确认。
服务进程不接收 READY 管道；watchdog→systemd 的 READY=1 保留。

dcpctl status 在监督器在线和离线时均展示运行投影；--runtime-db 可以显式指定只读路径。
在线统一经 status_query 读取监督快照、已校验的原生运行描述、一次投影和源配置摘要，正常路径零描述子进程。
运行配置来自 `run/instances/<实例键>/<代次>/config.yaml` 快照；源正文变化、缺失、不可读分别显示，恢复原文后恢复未变。
`--verbose` 提供源配置位置、摘要、管理代次及描述来源，不返回配置原文。角色、端点和期限修改须明确重启生效。
`run/supervision.json` 保存意图、预算、跨 boot 耗尽事实及未完成操作，同 boot 才恢复单调退避时间；process.json 由原生维护实际身份、描述、阶段和退出码，.pid 不是接管的唯一证据。
初始化前原生取得实例锁并等待幂等授权，授权期限 120 秒；管理端口使用版本及代次隔离，SO_PEERCRED 只准运行用户/root。
已接管健康实例不因投影不可用而终止。无法核验时阻止重复启动；旧 boot 仅作历史。首次升级须完整停旧启新。
停止/重启先记意图和旧代次，维护备份/提交保存在 `data/supervision/`；恢复不重复停止新代，回滚失败保留证据且不启动混合部署。
组件安装/卸载的原件由 FileJournal 唯一备份和恢复；SQLite 与暂存清理失败仍执行文件恢复，最后汇总错误。
维护记录独立限 4 MiB，完整计划去重并在目标变更前预检，超限零目标变更；原生进程记录保持 64 KiB。
原生描述新增 effective_operations，每项带 name、max_input_size、max_result_size；旧汇总限额取启用操作的最大值，不依排列顺序。
ManagedProcess 只比较调用方显式声明的通用名称，不解释插件描述 JSON。
全套卸载、布局迁移和自启未扩展为全面抗断电事务，仍按各入口已实现的普通异常回滚保证。
离线核验本地运行记录并显示监督器离线；只有停止且无有效描述时才配置描述回退，最多四路，成功/失败均随输入指纹失效。
格式10/11/12/13/14标为historical，格式15 的过期提交标为 stale；进程存活、启动已确认和登记快照分别展示。
启动后不以数据库投影作为周期健康探测或重启策略。升级时配套更新程序与工具；静态 plugin.db 仍为 Schema 12。

## 8. 网络与版本边界

平台没有调用者认证；实例 UUID 用于代际隔离，不是安全凭证。网络访问控制由部署环境提供。
UUID v4 首次使用时充分读取系统熵作为进程根种子，getrandom 不可用时尝试 /dev/urandom；
成功初始化后派生线程生成器，运行期不为每个身份重新读取熵源，临时熵源故障不会使文件预留或任务标识生成失败。
首次初始化时两个熵源均不可用则回滚启动，不以时间或 PID 替代随机种子。UUID 不用于安全凭证。
工作流仍在单个子调用边界处理构造或派发异常，执行原批次失败策略并保留在途子执行事实。
内部实例广告在复制业务字段前执行元数据长度检查；线上端点最多 259 字节，拒绝超长前导零端口。
Platform 与插件的公共及内部 RPC 要整套切换；当前 HTTP v4，静态格式 12，不能与旧宿主/旧 RPC 混用。
项目尚未上线，不维护历史静态库迁移；开发环境使用当前 Schema/catalog SQL 重新建库，并按需登记自定义身份。
Job 不持久恢复，控制节点重启后旧 Job 和结果不恢复；当前 HTTP 不公开 Job 查询或额外结果获取接口。
执行节点恢复登记并确认新的控制 UUID 后，仅回收结果/取消、插件主动退出及执行/通信排空均已收敛的旧代记录；
未知执行继续保留信用，不重放任务，也不伪造旧控制的报告确认。
日志不记录完整业务 payload，关联使用 job_id/request_id/plugin_id/version/instance_id。

### RPC 版本与整套升级

RPC 版本只在 `cmake/DcpRpcVersion.cmake` 定义，构建生成 `dcp/ProtocolVersion.h` 并从同一来源生成元数据。
公共 `.proto` 直接维护，package 与 C++ 命名空间固定；插件两阶段登记、节点登记和反向探测的请求与响应均校验版本严格相等。
缺失版本为 0，在广告解析、登记和探测副作用前拒绝；后续消息通过准确会话与任务绑定校验。
插件心跳与注销精确匹配 endpoint、instance_id、session_id，不注册历史带版本服务名或转换层。

公共协议为 execution_types、plugin_registration_messages、plugin_registration_service、task_execution、
task_lifecycle、workflow 六个文件，详情见 [公共协议](../src/contracts/protocol/README.md)。
静态身份 Schema 12、运维投影格式 15、HTTP v4 与声学结果profile 分别维护各自合同，不能用其中一个版本推断另一个。
升级先停止根接纳，取消并排空旧任务，停止旧插件与平台，再按依赖顺序启动配套的新组件；不重放旧任务。

## 9. 合同与协议开发

公共 C++ 值合同属于 contracts；公共 Proto 独立位于 contracts/protocol，平台内部 Proto 归所属业务。
值目标不依赖存储、通信或运行生命周期；共同通信属于 transport，正文与文件事务属于 infra/payload、infra/storage。
完整职责与执行规则见 [架构](architecture.md)，所属模块 README 描述局部维护入口。

| 公共值头 | 用途 |
|---|---|
| contracts/PluginContract.h | 发布身份与操作定义 |
| contracts/PluginRegistration.h | 发布上限、启用项和登记投影 |
| contracts/ExecutionCall.h | 正式输入、首次下发绑定及已有任务引用 |
| contracts/ExecutionOutcome.h | 结果、回执与失败事实 |
| contracts/ExecutionState.h | 执行进度与真实退出状态 |

冻结版本表和 PreparedRootCall 属于 Platform 内部值；作者通过 PluginExecutionContext 提交逻辑目标、操作和输入，
不能填部分发布模拟请求。ForPlugin 接收 string_view，在句柄内拥有插件 ID；输入与成功结果拥有字节正文，仅可移动。
requestId 由 DCP 生成，RPC 边界检查必填和 128 字节上限后按原值关联，内部任务树不重复扫描格式。
NodeSession 的身份、容量和心跳与 NodeControlClient 的地址和 RPC 参数分别维护，心跳策略由代码装配。

Proto 共用 cmake/DcpProto.cmake，每个文件只生成一次；显式声明 IMPORT_DIRS/DEPENDS，重复文件或生成名在配置时失败。
protoc 来自 protobuf::protoc，生成代码与运行库版本保持一致。公共客户端核对每个方法的固定服务、全名和请求/响应类型。
协议类型停留在适配层，TaskPublication/ExecutionPublication 是本地与 RPC 共用的正式发布入口。
combined 的共享协议入口由 Generation 单次注册，业务组件继续维护状态和完成权。

插件作者头位于 plugins/framework/api，入站绑定归 framework/delivery，统一执行与子调用归 framework/execution。
可选输入支持分别链接 dcp_plugin_json_input、dcp_plugin_input_snapshot，核心执行目标不传播 JSON 或快照后台 IO 依赖。
TaskInvocationClient 停止新调用后保留最终报告；所有执行尾部退出后再 Close/WaitDrained，不在自身完成回调中等待排空。
编码失败按传输错误暴露，不改写已提交的业务结果。外部原核与 Model 算法包的维护边界见 [代码目录说明](../src/plugins/README.md)。

合同变更先核对正式消费者，按验证指南选择 contracts、infra、transport 及受影响的 Platform/插件集成测试。
旧 payload suite 已归入 infra；先用 --list 确认选择非空。未来建议及未验收环境集中记录在 [当前待办](work-items.md)。

### 插件独立构建入口

默认构建：`./scripts/build.sh release`；仅框架/SDK：`./scripts/build.sh release --sdk-only`。
选择一个或多个插件：`./scripts/build.sh release --plugins model` 或 `--plugins acoustic,model`。
首次本地 submodule 初始化使用 `git -c protocol.file.allow=always submodule update --init plugins/acoustic plugins/model`；
后续托管 URL 不需要本地文件协议选项。未选择的插件不注册消费者测试；显式请求空集合会失败。
现有全量包前置命令为 `./scripts/build.sh release --plugins acoustic,model`，包格式和安装命令保持。
公共依赖唯一声明在 `sdk/conan/dependencies.py`；仓外插件通过安装的 `share/dcp/sdk/prepare.py` 准备依赖。
SDK 安装：`cmake --install build/release --prefix <SDK目录> --component plugin_sdk`。
详细依赖准备、SDK 消费和托管切换见 [插件开发](plugin-development.md)。
