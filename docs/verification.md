# 验证指南

本文维护验证入口、选择规则、验收边界和少量可追溯结果。当前设计见 [architecture.md](architecture.md)，配置、接口和交付用法见 [reference.md](reference.md)，未闭环事项统一见 [work-items.md](work-items.md)。

本轮结果与历史结果分别记录源码及环境范围；较早记录不能替代当前未提交源码组合、后续修改或目标部署环境的验证。

## 2026-12-06 宿主 ABI 夹具迁移与发布验证

- `python3 scripts/ci/run-isolated-tests.py release --suite all` 按本轮范围筛选 28 项。带 `cbor2` 和 `cbor-x`
  的隔离 x86_64 Release 环境 28/28 通过，覆盖 SDK、真实全量安装包、声学三拓扑、Model CLI 和部署控制。
  移除依赖路径后，9 个对应 CTest 目标全部标记为跳过。日志见 `build/verification/abi-fixture-release-final.log`。
- 通用宿主、运行时、任务交付和平台用例直接构造进程内 C 函数表，覆盖输入信用提前归还、
  停机时迟到结果释放、工作流窗口和回执、失败排空及平台错误流。ASan/UBSan 6/6 通过，
  保持泄漏检查并沿用既有 brpc 抑制。ABI 子调用窗口定向用例另通过 ASan/UBSan。
  `ChildCallsTest` 仍保留部分旧执行夹具。目标依赖门禁、LLVM 18 格式和补丁检查通过。
- 本机回环使用两套声学 C ABI 产物，只替换目标实例并在同一端点回滚到上一套产物。
  稳定实例的 PID 和实例 ID 保持一致，目标的三代实例 ID 不同，灰度代已写入真实输入快照。
  切换期间 22 个 HTTP 请求均返回相同 CBOR，见 `build/verification/abi-fixture-performance/rollout.log`。
- 本机单槽声学 HTTP A/B 复测使用迁移前 Release 声学产物，每组 40 对延迟样本及 6 轮吞吐样本。
  默认请求及 361 条声线请求的 CBOR 均为 210 字节且逐字节一致。最终配对延迟差中位数分别为
  -0.067 ms、-0.086 ms，吞吐中位数变化约 -1.1%、+6.1%，进程峰值 RSS 增加 224 KiB。
  401 × 501 接收网格使用 20 对延迟样本及 6 轮吞吐样本。两侧 1,607,305 字节 CBOR 逐字节一致，
  配对延迟差中位数 +0.227 ms，吞吐约 -0.2%，进程峰值 RSS 增加 1,460 KiB。
  日志和原始样本位于 `build/verification/abi-fixture-performance/`。
- 工作区内找到的三个真实 Model 动态库均为 AArch64，未识别到明确声明 `cstr` 的真实包。本机为 x86_64，
  已有 ARM64 容器的 `/bin/true` 返回 `exec format error`。目标机运行、两种签名的真实 Model 包、
  目标负载性能和正文复制量、目标部署环境的实例回滚仍待验收。

## 2026-12-05 ABI 执行直连与宿主策略收口

- `scripts/ci/run-isolated-tests.py release --suite all` 按改动范围筛选 33 项，全部执行并通过。
  覆盖进程内 C 函数表及 dlopen、四种工作流、声学三拓扑真实 CBOR、Model 两种算法调用、受管启动和真实全量安装包。
  日志为 `build/verification/abi-refactor-release.log`。
- 安装 SDK 消费者用严格 C99 编译作者头，用 C11 固定关键 ABI 偏移和前缀长度。
  `test/scripts/test_plugin_sdk.py --build-dir build/release --verify-plugins` 隐藏 DCP 源码后独立构建两个正式插件。
- `scripts/ci/check-target-dependencies.py --build-dir build/release` 通过。三个仓库的补丁检查及改动 C++ 文件的 LLVM 18 格式检查通过。
- 全量安装事务覆盖声学缓存与快照归入实例目录、路径冲突、链接保留及中途失败回滚。
  继续验证 aarch64 实机、真实 Model 包和目标负载配对性能。仓内部分旧 C++ 测试夹具仍待替换。

## 2026-12-05 开发分支切换到通用插件宿主

Acoustic 和 Model 从安装清单启动 `bin/dcp_plugin_host`，共享宿主程序，各自交付清单、动态库和业务默认配置。
旧程序构建目标、旧 C++ SDK 导出和草案实例字段退出交付范围。Model 外部算法包继续使用
`model_info.json + lib/`，并保留 `string_ref` 与 `cstr` 两种调用约定。

- `scripts/ci/run-isolated-tests.py release --suite all` 按新入口筛选 32 项，全部通过。
  覆盖声学三种 HTTP 拓扑、Model 两种算法 ABI、工作流、管理工具和看门狗恢复。
  日志为 `build/verification/new-entry-final.log`。
- `scripts/ci/check-target-dependencies.py --build-dir build/release` 通过实际头闭包、链接依赖和动态库检查。
- x86_64 Release 的真实全量包验证覆盖安装、插件启动、模型导入、实际 HTTP 计算、停止和组件卸载。
  卸载 Acoustic 时，已启动的 Model 实例保留 PID，仍由共享宿主继续运行。
- Acoustic 和 Model 分别通过自己的 Conan 配方和已安装的 `DcpPluginAbi` 构建并安装到临时前缀。
  `nm -D --defined-only` 检查两个正式动态库均只导出 `dcp_plugin_entry_v1`。
  `readelf -d` 未发现 DCP 宿主、brpc 或 protobuf 动态依赖。
- 本轮的验证范围为 x86_64 开发分支。目标机性能对照和 aarch64 正式部署属于独立验收。

## 2026-12-03 B 方案审查整改验收

- H1/H2、M1/M2、L1/L2/L4/L5：宿主依发布策略装配，ABI 表和调用字段按长度协商。
  原生输入支持直接写入或逐块追加。Model 热接收使用追加，避免整块预清零，`cstr` 在适配器内保证终止符。
  快照测试通过原生二进制输入核对文件扩展名与完整正文。无效配置在创建实例日志文件前被拒绝。
- M3/M4：宿主保持代次所有权到执行和传输排空之后。实际动态库夹具覆盖缺失入口、短表、部分可选表、
  无效结果、超限、旧输入代次和释放重入。新描述通道可交付超过 64 KiB 的发布描述。
- L3/M5：M1 的真实计算迁移到 C ABI。四种拓扑均覆盖工作流、嵌套、取消和大结果，共 16 项。
  旧 C++ `Plugin.h` 与 `9b9da0c7` 的作者头逐字节一致。旧可执行入口供灰度和按实例回滚。
- Release 使用 `scripts/ci/run-isolated-tests.py release --suite all` 定向回归 39/39，
  包含声学三拓扑的新旧入口和 Model 两种外部算法 ABI。原生直写与释放回入补验 5/5。
  目标依赖检查和两个插件的 SDK-only 独立构建通过。
  两个 ABI 包和两个宿主的新旧安装组合完成 8 组 `inspect/verify`。
- 本机真实 HTTP 验证了 Acoustic 和两种 Model ABI 的新旧实例并行、切换和回滚。单求解线程的
  声学正文逐字节一致，多线程下新旧入口均出现末位浮点差异，按仓库声场误差断言通过。
  两种 Model ABI 的新旧 HTTP 结果均逐字节一致，每份 1,310,741 字节。
- 20 对 60 MiB Model 热接收测得新旧配对耗时差中位数 -0.037 ms。声学默认和 361 条声线两组
  x86_64 HTTP 小样本的配对延迟差中位数在 -0.031 到 +0.165 ms，局部吞吐有升有降。
  单槽复测的配对中位差为 -0.024 和 +0.081 ms，同版 A/A 对照为 +0.106 和 +0.060 ms。
  ABI 进程峰值 RSS 在三次 A/B 样本中高 604 至 852 KiB。当前数据不足以通过目标工作负载的整体验收。
- aarch64 的 C11 夹具在 QEMU 内实际动态加载新旧 ELF，验证双向函数表与调用前缀布局。
  正式宿主和两种插件的目标机运行仍待验收。ASan/UBSan 两个目标通过，TSan 的 ABI 夹具通过。
  TSan 宿主生命周期测试报告 brpc `RemoteTaskQueue` 竞争，同一报告可由只链接 brpc 的程序复现。
  原始报告保留，未新增抑制项。

证据位于 `build/verification/plugin-host-audit-*`。正式部署默认入口、旧 SDK 与旧入口的退役仍取决于
目标机性能、正式产物验收和第三方线程检测缺口。

## ABI 声学系统测试依赖

声学 HTTP 与消费者合同测试需要 Python `cbor2==5.6.5`，Postman 跨语言消费还需要 Node.js 和
`cbor-x==1.6.9`。可在隔离目录安装，通过 `PYTHONPATH` 与 `NODE_PATH` 交给 CTest 使用的解释器。
未提供测试依赖时，相关用例以返回码 77 标记为跳过。发布验收需提供这些依赖并确认所选用例实际执行。

## 2026-12-02 ABI 运行包业务配置与审查复核

- 在 WSL x86_64 Release 执行
  `cmake --build build/release --target dcp_plugin_host dcp_acoustic_abi dcp_model_abi dcp_plugin_host_lifecycle_test`，
  构建通过。
- 提供 `cbor2` 和 `cbor-x` 后，通过 `scripts/ci/run-isolated-tests.py release --suite all` 定向回归
  9/9，覆盖三种拓扑的实际声学 CBOR 结果、Model 的 `string_ref` 和 `cstr`、
  旧入口、宿主生命周期及 SDK 消费。ABI CLI 新增包默认值、实例覆盖和无效包配置回归。
- 分别安装 `plugin_host`、`acoustic_abi`、`model_abi` 到干净前缀，两个 `config/plugin.json`
  与各自仓库源文件一致。安装后的宿主可直接读取声学包并报告默认并发 8。
  两个插件分别消费本次安装的 C 头独立构建，构建包都包含各自的业务配置。
  `scripts/ci/check-target-dependencies.py --build-dir build/release` 通过。
- 两个安装库均只导出 `dcp_plugin_entry_v1`，未链接 DCP、brpc 或 protobuf。实际入口在 x86_64
  均回报 96 字节函数表，并拒绝 88 字节的调用方。当前宿主仍按完整表长校验，ABI 扩展兼容待整改。
- 此前的声学候选包没有 `configuration`。新版宿主拒绝原包，保留旧库并补齐清单和配置后
  `--inspect` 通过。此前的候选宿主不能用新版声学库进行无实例配置的 `--inspect`。
  默认部署切换前仍需验证灰度与回滚，以及 aarch64 和端到端性能对照。

## 2026-12-02 通用宿主与两个 ABI 插件的 x86_64 验证

通用宿主从 `plugin.json` 加载动态库，复用既有登记、任务流、停止和结果交付。Acoustic 改用宿主快照与直接结果移交。
Model 的输入接收工厂先预留长度，再把流数据追加到适配器拥有的字符串。冷输入直接读取到适配器的恢复缓冲，
`string_ref` 和 `cstr` 继续调用现有 C++17 算法 ABI。

- `scripts/ci/run-isolated-tests.py release --suite all` 定向回归 10/10，覆盖三拓扑声学 ABI、Model 新旧进程、
  Model 包、CLI、SDK 安装消费及两组实际传输。SDK 的相对工具链路径按构建目录解析后复验通过。
- `ctest --test-dir build/release -R 'dcp_model_(abi_cli|cli)_test' --output-on-failure` 2/2。
  两个入口分别执行 35 项合同用例。ABI 入口的 inspect 已恢复只读取发布和包元数据的规则。
- `plugin_abi` 的安装头只有 Abi.h。两仓使用该安装前缀执行 ABI-only 配置和构建，动态库只导出
  `dcp_plugin_entry_v1`。实际生产目标依赖检查通过。宿主及两个运行包可分别安装到同一暂存前缀。

范围为本地 x86_64 Release 和安装验证。工作流 ABI、默认部署切换、旧入口退役、新旧版本灰度和端到端性能同基线
对照仍待验收。当前没有 aarch64 运行结果。构建和定向回归日志位于 `build/verification/plugin-host-abi-p0/`。

## 2026-12-01 通用插件宿主 P0 结果交付与 Model 输入

`Payload` 支持接管外部内存，以借用视图发送。现有 TaskStream 对该视图沿用 IOBuf 分块借用，
最后一个发送引用退出后释放外部拥有者并归还发送额度。回归覆盖完整多块结果、取消后迟到结果、超限、
接收失败和流尾部排空；每个外部缓冲只释放一次。

- `scripts/ci/run-isolated-tests.py release --suite all -- -R ... --parallel 2 --output-on-failure`
  联合重编译后，Payload、TaskStream、直接交付、声学执行器与 HTTP、Model 包/进程/CLI、HTTP 与 Job
  共 12 项通过。实际结果见 `build/verification/plugin-host-abi-p0/owned-result-regression.log`。
- `python3 -B build/verification/plugin-host-abi-p0/run-acoustic-stream.py` 用生产声学输出目标构建实验动态库。
  真正生成的 210 字节 CBOR 经生产 TaskStream 到达接收端，长度和正文哈希一致；另用 256 MiB 合成结果验证
  同一路径的上限传输。两条路径的发送端均借用原地址，释放一次后归还额度。
- `python3 -B build/verification/plugin-host-abi-p0/run-model-input.py` 通过实验 C 边界分块向适配器字符串追加正文，
  `string_ref` 处理 60 MiB，`cstr` 处理 5 MiB。两条路径追加过程中地址稳定，复用现有 C++17 模型夹具，
  返回内容逐字节校对通过。
- 同一 TaskStream 内交替比较 256 MiB ABI 缓冲与原生字符串。从提交到接收完成，首轮 5 对样本的中位配对差
  为 +31 ms。固定 CPU 0–3，预热后复测 11 对，中位配对差为 -23 ms，峰值 RSS 中位配对差为 -600 KiB。
  两轮差值方向不一致。这是单机传输诊断，正式性能门槛按插件迁移前后的完整端到端负载判断。
  样本见 `acoustic-stream-compare.log` 与 `transport-comparison.json`。
- ASan/UBSan 插桩 Payload 和 TaskStream。外部载荷单测 8 次通过，保留完整 LSan 检测。
  流用例和旧字符串对照均报告 brpc 启动的 `_keytable_pool` 分配，当前依赖源码注释明确标为设计保留。
  仅对该启动栈应用 LSan 抑制后，四条流所有权用例各复验 8 次通过。bthread 未插桩并报告栈切换提示，
  结果仅覆盖本次插桩的 DCP 源码。原报告和复验见 `ownership-sanitizers*.log`。

上述结果覆盖真实发送机制和已有模型夹具。正式 B 宿主的执行入口、Model 接收工厂、端到端配对性能、
目标机和跨版本宿主仍在验收范围内。三份迁移前 Release 可执行文件保留在 `build/verification/plugin-host-abi-p0/baseline/`。

## 2026-12-01 通用插件宿主 P0 局部 ABI 实验

执行 `bash build/verification/plugin-host-abi-p0/run.sh`。WSL x86_64 下，C11 编译 ABI 头；Clang 18
构建 C++17 夹具动态库，GCC 构建 C++20 宿主，双方使用本机 GCC 的 C++ 运行库。夹具仅导出一个入口，宿主拒绝过短函数表。
对 256 MiB 已触页正文做全量扫描。借用路径保留原地址，峰值 RSS 为 265796 KiB，重建字符串路径为 527932 KiB。
两个路径在另一个线程释放正文，确认一次释放后卸载。GCC 的 ASan/UBSan 组合复验借用路径通过。

证据位于 `build/verification/plugin-host-abi-p0/final.log`。实验构造正文，验证范围止于宿主借用与卸载。
生产 `Payload` 当前持有 `std::string` 或文件租约，尚需验证实际 Task Stream 接管缓冲、失败路径及真实发送尾部。
正式声学指标、Model string_ref 输入完整链路、aarch64、新旧宿主兼容和 TSan 留在 P0。

## 2026-11-30 SDK 五个公开头

在 WSL x86_64 的 Release 构建验证 `DcpPluginSdk 2.0.0` 的 `author_api_v4`。
安装消费测试核对 `include/` 全部文件，清单为 `Types.h`、`Plugin.h`、`Process.h`、`Workflow.h`、`Input.h`。
测试同时隔离 DCP 的 `src`、`test`、`plugins` 和 `sdk` 目录，用搬移后的 SDK 编译普通计算、子调用及进程入口。

- `python3 -B test/scripts/test_plugin_sdk.py --build-dir build/release --isolate-sources` 5/5，覆盖安装清单、搬移消费及私有目标名。
- 同一脚本的 `--verify-plugins` 用已安装 SDK 独立构建和验证，Acoustic 7/7、Model 1/1，Acoustic `--inspect` 通过。
- `cmake --build build/sdk-boundary/decouple-sdk-only --parallel 3` 在关闭 Platform、具体插件和测试目标的配置下通过。
  用该构建安装并搬移 SDK，`--isolate-sources` 5/5。
- `test/scripts/test_target_dependencies.py` 56/56。`scripts/ci/check-target-dependencies.py --build-dir build/release` 通过。
  Ninja 实际依赖显示六个正式插件编译单元只使用所需的 SDK 头，无 DCP `src` 内部头、`Workflow.h`、YAML、
  brpc、protobuf 或日志库头。两个插件的编译命令均无 DCP `src` 搜索路径。
- `python3 -B scripts/ci/run-isolated-tests.py release --suite all -- --parallel 2 --output-on-failure`
  完成联合编译及全量回归，135/135，332.81 秒。`scripts/verify.py output`、clang-format-18 和工作树差异检查均通过。

证据见 `build/sdk-boundary/five-headers-*.log`。本轮覆盖本地 x86_64 Release，未覆盖 Debug、aarch64 或部署环境。

## 2026-11-30 普通执行、工作流和日志解耦

基线为 DCP `f8341498`、Model `c784ff21`、Acoustic `f997a1a7` 加本次工作区修改。
验证使用 WSL x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1 和 Release。

- `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 ./scripts/build.sh release --plugins acoustic,model` 联合构建通过。
  `scripts/ci/run-isolated-tests.py release --suite all -- --parallel 2 --output-on-failure` 首轮 134/135。
  唯一失败为安装 SDK 的静态适配库下游无法加载 fmt。最终构建复验 SDK、工作流子调用、执行运行时、
  宿主生命周期、统一执行、Model 插件与正式进程、Acoustic 执行器，8/8 通过。
- 关闭 Platform 与两个插件后构建 SDK-only。对该构建运行
  `test/scripts/test_plugin_sdk.py --build-dir build/sdk-boundary/decouple-sdk-only --isolate-sources`，5/5 通过。
  覆盖普通执行头、显式工作流接口、日志经过私有静态依赖消费。以 `--verify-plugins` 独立构建测试，
  Acoustic 7/7、Model 1/1，Acoustic `--inspect` 通过。
- 从 `build/release` 的 Ninja 实际编译依赖核对，两个插件的 6 个正式编译单元均未包含工作流调用、
  宿主装配、登记、内部任务或 spdlog/fmt 头。依赖边界脚本合同测试 55/55，
  `scripts/ci/check-target-dependencies.py --build-dir build/release`、clang-format-18、
  `scripts/verify.py output` 和各工作树的 `git diff --check` 通过。

证据位于 `build/sdk-boundary/decouple-*.log`。本轮未覆盖 Debug、aarch64 或目标机部署。

## 2026-11-29 SDK 启动与运行配置边界

基线为 DCP `9b5399a8`、Model `0853d3d`、Acoustic `8cd48d2` 加本次工作区修改。
公开接口为 `DcpPluginSdk 2.0.0` 的 `author_api_v2`。使用 WSL x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1 和 Release。

- `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 ./scripts/build.sh release --plugins acoustic,model` 联合构建通过。
  `scripts/ci/run-isolated-tests.py release --suite all -- --parallel 2 --output-on-failure` 首轮 134/135，
  唯一失败是 Model 非法实例名错误文本。恢复原诊断后以同一入口选择 Model CLI、真实进程、宿主生命周期、
  启动配置、实例装配及 SDK 消费，最终 6/6 通过。
- 关闭 Platform 和具体插件的 SDK-only 配置构建通过。对该构建运行
  `test/scripts/test_plugin_sdk.py --build-dir build/sdk-boundary/remediation-sdk-only --isolate-sources`，
  SDK 移位、公开头编译及入口检查 5/5 通过。同一脚本以 `--verify-plugins` 运行安装消费门禁，
  隔离 DCP 的 src/test/plugins 后 Acoustic 7/7、Model 1/1，Acoustic `--inspect` 通过。
  测试使用同一 Conan 工具链及已固定版本的 Python cbor2，整改前 SDK 在 Model 的 CMake 配置阶段被拒绝。
- `test/scripts/test_target_dependencies.py` 55/55，`scripts/ci/check-target-dependencies.py --build-dir build/release`、
  `scripts/verify.py output`、相关 C++ 的 clang-format-18 和各工作树的 `git diff --check` 均通过。

证据位于 `build/sdk-boundary/remediation-*.log`。覆盖本地 Release 联合运行和安装消费，
未覆盖 Debug、aarch64、Sanitizer 或目标机部署。

## 2026-11-29 插件 SDK 作者边界收敛

基线为 DCP `9e3f40e6` 加已有拆仓及本轮工作区修改。保留用户原有改动，DCP 主仓库未提交。
两个独立仓库与 submodule 检出已同步本地提交，gitlink 已更新；未推送外部远端：

- acoustic：`8cd48d29c1177bb7ee168b17b9414be74d30e528`。
- model：`0853d3d75a52f75f499e33c7ba8d0ad810ac5802`。

固定 SDK 维护入口为 `sdk/`；安装公开头由 26 个收窄为 19 个，不含内部执行头与生成 Proto。
作者请求不公开 RuntimeAdmissionLease、Payload、TakeInput；其字节值实现进入 plugin_api。
输入先销毁正文再归还信用，移动赋值也保留此顺序。上下文端口和装配构造器仅供内部绑定。
公共 CLI、ManagedProcess 与退出记录收回 RunPluginMain，HostApp/Shutdown/实例代次配置不再安装。
算法源码未改；公共依赖版本和选项集中到 sdk/conan/dependencies.py，插件只声明额外依赖，
独立构建通过安装的 prepare.py 准备同一依赖图；没有新增 Conan SDK 发布包。

实际环境：WSL/Ubuntu、x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1、LLVM 18、Release。
构建与完整测试命令：

~~~bash
DCP_BUILD_JOBS=4 DCP_OFFLINE=1 ./scripts/build.sh release --plugins acoustic,model
PYTHONPATH=/home/ss/workspace/dcp/build/verification/review-python NODE_PATH=/home/ss/workspace/dcp/build/verification/cbor-phase1-20261105/cross-language/node/node_modules DCP_BUILD_JOBS=4 python3 -B scripts/ci/run-isolated-tests.py release --suite all -- --parallel 2
~~~

- 联合构建通过，完整 Release **135/135**，310.56 秒，普通 UID、独立网络空间并移除 DAC 绕过能力。
  最后入口参数改为同步借用后，SDK 消费、Model CLI 与宿主生命周期 **3/3** 定向复验通过。
- `python3 -B test/scripts/test_plugin_sdk.py --build-dir build/release --isolate-sources`：**5/5**。
  覆盖安装搬移及隐藏 src/test/plugins 后编译运行；API 单独链接、字节移动/赋值及重复释放；
  公共头自包含、未传播 brpc/protobuf/yaml-cpp/spdlog 编译依赖；CLI 描述失败及互斥参数；
  缺少插件和 Conan 失败退出码传播。SDK-only 最终构建及同一测试 **5/5** 通过。
- `source .offline-env/bootstrap.sh --quiet` 后执行证据脚本
  `python3 -B build/sdk-boundary/validate_standalone.py /tmp/dcp-standalone-0c9oukv7`：
  安装 SDK 的 prepare.py 在匹配 profile/lock、禁远程和禁止补编译依赖条件下准备两个仓外插件；
  隐藏 DCP 源码后实际构建、运行，声学 **7/7**、Model **1/1**；最终入口签名调整后同样复验通过。
- 离线清单回归 **11/11**、分发生成器 **11/11**、验证入口规则 **22/22** 通过。
  公共清单静态提取、分发暂存与 Docker 依赖层均同步；SHA256SUMS 仅更新涉及的 verify.py 校验值。
- 所有已选消费者顺序编译后，`scripts/ci/check-target-dependencies.py --build-dir build/release` 通过：
  标准分区、JSON 功能面、生产禁链、真实头依赖、独立测试链接和动态库。先行检查遇到 STALE
  Ninja 依赖记录的失败保留，不计通过；顺序重建消费者后取得有效闭包。
- 本轮 18 个手写 C++ 文件 clang-format-18 检查、三个仓库 diff --check 及生产裸输出规则通过。
  请求、宿主启动/代次与两个 Main 共五个编译单元运行 clang-tidy-18；入口新增的参数复制提示已消除。
  既有头文件的 const 成员/局部常量命名和冗余初始化提示不扩展整改，不把非阻断检查解释为零提示。

证据目录：`build/sdk-boundary/`，包含基线、构建、完整/定向测试、仓外消费和静态检查日志。
本轮不替代 GCC 13 最低工具链、aarch64、完整 Docker 构建、外部算法实机及 sanitizer 验收，
不改变 RPC/HTTP/Model ABI、算法结果和既有部署机制。

## 2026-11-27—28 插件独立仓库与最小 CMake SDK

源码基线为 DCP `9e3f40e6` 加本次工作区修改，主仓库未创建提交；保留本轮前已有改动。
acoustic/model 的相关历史分别提取到同级独立仓库，通过 `plugins/acoustic`、`plugins/model`
可选 submodule 接入，当前仅使用本地相对 URL，未配置外部远端、未推送。

- acoustic：`5b2025a7d0b884055c1870c210a5ca24c5028afe`，含算法、reader、测试和声学夹具来源历史。
- model：`8d1afed97b15daccbf122591c2d9971dc2101aad`，含加载宿主、两 ABI 夹具及测试。
- SDK 直接导出现有作者接口、宿主和必要支持目标；未新增运行时抽象、协议或通用插件包格式。
- 迁移后 57 个声学 `.cpp/.h/.hpp` 与原 DCP HEAD 逐字一致；科学实现未修改。

证据目录：`build/plugin-split/`。环境为 WSL x86_64、普通 UID 1000、GCC 15.2、CMake 4.2.3、
Conan 2.29.1；联合构建并行 4，正式测试并行 2，沿用项目网络和 DAC 隔离。
第三方依赖复用现有离线 profile/lock；独立插件验证使用 `--no-remote --build=never`。

| 实际验证 | 结果 |
|---|---|
| `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 ./scripts/build.sh release` | 无插件核心构建通过 |
| 同入口追加 `--plugins acoustic,model` | 两插件联合 Release 构建通过 |
| 已配置依赖下，`cmake -S . -B build/plugin-split/sdk-only -DDCP_BUILD_PLATFORM=OFF -DDCP_PLUGINS=` 并构建 | SDK-only 通过；不构建 Platform 或具体插件 |
| `validate_single_builds.py` 在上述目录依次配置 model/acoustic 并构建对应目标 | 两种单插件实际构建均通过，随后恢复空插件配置 |
| `test/scripts/test_plugin_sdk.py --build-dir build/plugin-split/sdk-only --isolate-sources` | 3/3，通过 SDK 安装移位、隐藏 DCP src/test/plugins 后编译链接运行；选择失败路径通过 |
| `validate_standalone.py` 使用安装 SDK，在临时源码副本构建两插件并隐藏 DCP src/test/plugins | acoustic 7/7、model 1/1；正式 acoustic inspect 成功 |
| `validate_core_absence.py` 隐藏全部具体插件源码 | 核心构建入口、安装、身份库及门禁脚本 5/5，通过 |
| `DCP_BUILD_JOBS=4 python3 -B scripts/ci/run-isolated-tests.py release --suite all -- --parallel 2` | 最终 135/135，通过，314.98 秒 |
| `scripts/ci/check-target-dependencies.py --build-dir build/release` | 标准分区、JSON 功能面、职责、链接和实际头闭包通过 |
| `scripts/verify.py output`、`format --all`；Python AST；两种 diff check | 通过 |
| 临时 Git 索引中按 `.gitmodules` 初始化两个仓库并核对 gitlink | 实际检出通过；独立仓库与 submodule HEAD 相同且工作树干净 |

全量测试提供 `PYTHONPATH=build/verification/review-python` 和
`NODE_PATH=build/verification/cbor-phase1-20261105/cross-language/node/node_modules`。
覆盖三种声学 HTTP 拓扑、两 Model ABI、任务取消/真实排空、完整组件包安装升级与既有运维行为。
前轮路径和夹具失败保留在分阶段日志中，修复后完成定向复验及上述最终全量验收，不以旧结果代替。

未运行 Debug、Sanitizer、aarch64、最低工具链实机、远程 CI 或完整 Docker 构建。
未重测历史性能；迁移后的性能工具回归尝试因未准备其专属性能二进制夹具未完成，不记为通过，
也不改变此前科学性能判定。普通独立科学测试、正式进程与真实交付消费者已通过。

## 2026-11-25 主分支合入后输出门禁与离线校验修复

`v3.0.0` 已快进至 `9e3f40e6`，本次验证覆盖该提交加本轮门禁、回归及校验清单修改。
`bootstrap.sh` 在该提交调整缓存准备条件后遗漏刷新 SHA-256；核对分发文件后确认只有此项不匹配，
仅更新它的校验和，不修改脚本或依赖归档，不跳过完整性检查。

V01 已按诊断生命周期收口：保留 `ManagedProcess::Finish` 在日志不可用时的最后 stderr 诊断，
以及独立信号 CLI 的 stderr 合同。门禁先剥离注释和字符串，再识别两个明确登记的完整函数体，
仅允许其中的 stderr；同文件其他函数、stdout、其他 Main、注释伪签名及不完整函数体均有拒绝回归。
没有修改生产输出、日志装配或停止顺序。

证据目录为 `build/verification/merge-v3-fixes-20261125/`，每个命令的日志及退出码见同目录
`results.tsv`。本机 WSL x86_64、普通 UID 1000；构建并行数为 4，CTest 并行数为 2。

| 检查 | 结果 |
|---|---|
| `python3 -B test/scripts/test_verify.py` | 22/22，通过 |
| `python3 -B test/scripts/test_offline_verify.py` | 10/10，通过 |
| `python3 -B test/scripts/test_offline_bootstrap.py` | 21/21，通过 |
| `.offline-env/verify.sh` | 17 个 recipe/source 归档静态完整性通过 |
| `python3 -B scripts/verify.py output`、`format --all` | 均通过 |
| `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 ./scripts/build.sh release` 及同入口 debug | 两配置均通过 |
| Release 隔离全量测试 | 132/132，311.49 秒，退出 0 |
| Debug 隔离全量测试 | 132/132，421.71 秒，退出 0 |
| `python3 -B scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | Debug/Release 均通过 |

全量使用 `DCP_BUILD_JOBS=4 python3 -B scripts/ci/run-isolated-tests.py <mode> --suite all -- --parallel 2 --output-on-failure`，
保留原 UID、独立网络及临时根，并移除绕过 DAC 的能力。
Python/Node 声学依赖复用已有 `build/verification/review-python` 与
`build/verification/cbor-phase1-20261105/cross-language/node/node_modules`，分别由 PYTHONPATH/NODE_PATH 指定。
不改测试断言或时限，不停止宿主服务。未运行 Sanitizer、全仓 C++ tidy、aarch64、远程 CI 或真实部署。
本次未变更依赖配方或归档，不将静态核验和已有缓存构建表述为空缓存依赖重编。

## 2026-11-15 执行退出回收、HTTP 查询准入与声学距离索引

WSL x86_64 Release 使用 `DCP_BUILD_JOBS=4 ./scripts/run_tests.py release --regex <选择>`
增量编译并分轮通过 26 个 CTest 目标，覆盖任务发布与协调、执行节点、HTTP、Platform 生命周期、受管部署和声学。
两条进程级回归在 在途 Model 请求中终止插件，分别验证看门狗在线确认和看门狗重启后恢复确认。
两者均检查旧任务记录归零、Platform PID 保持、替换插件可计算和正常停机。
执行节点回归另验证准确实例匹配、通信尾部仍占信用和已接管结果缺最终确认时的收口。

最终受管入口复验命令为
`DCP_BUILD_JOBS=4 ./scripts/run_tests.py release --regex '^dcp_(scripts_(managed_recovery|watchdog|deployment_control)|infra_managed_process|platform_application_end_to_end)_test$'`，
5/5 通过。测试为平台和插件分配不同端口。启动等待使用本次进程句柄，接管沿用已核验的运行描述。
三种声学 HTTP 拓扑首次因 Python 缺少 cbor2 未进入请求验证。将 `cbor2==5.6.5`
安装到 `build/verification/review-python` 后用 `PYTHONPATH` 指向该目录，三种拓扑均通过。
声学完整结果测试验证同一物理接收坐标在单点、双点、非均匀和均匀有序网格的复声压一致。

`git diff --check` 及 LLVM 18 的 `scripts/verify.py format`（本次修改的自有 C++ 与测试文件）均通过。
覆盖范围为本机 WSL。尚未执行全量测试、跨机器部署或独立声学基准测量。

## 2026-11-05 错误信息标签及 DCP 错误边界

原算法失败说明格式最终为“返回值 1, 错误码 301, 错误信息: 参数错误”。
空结果、容量超限、非法 JSON、执行异常等 DCP 检查失败保持既有错误码与说明。
执行 `DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release --regex '^dcp_model_(plugin|process)_test$' -- --output-on-failure -j 1`
及 `DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release --regex '^dcp_model_package_test$' -- --output-on-failure`，
合计 3/3 通过；空结果、超限、异常的已有断言通过。日志为
`build/verification/http-errors-20261105/model-label.log` 和 `model-empty.log`。
涉及 C++ 文件格式及差异检查通过；未部署，未扩大运行全仓测试。

## 2026-11-05 Model 原算法错误三项合并

按用户补充要求，HTTP error_message 使用“返回值 1, 错误码 301, 错误信息: 参数错误”格式，
分别来自导出函数返回值、失败 JSON 中整数 error_code 和非空字符串 error_message。
字段缺失或类型错误时省略对应项；HTTP 顶层 error_code 仍使用 DCP 编号，不新增 return_code 字段。
两种 ABI 回归覆盖零值、负错误码、缺失字段和类型错误，进程测试覆盖 HTTP 透传及长消息上限。

实际执行：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release \
  --regex '^(dcp_model_(package|plugin|process)_test|dcp_platform_combined(_remote)?_e2e_test)$' \
  -- --output-on-failure -j 1
```

5/5 通过，输出保存在 `build/verification/http-errors-20261105/model-details.log`；
涉及 C++ 文件的 LLVM 18 格式检查及 git diff --check 通过。
本轮未重复运行不受消息格式变化影响的 HTTP/声学套件，未运行全仓、Debug、Sanitizer 或仓库外客户端；未部署。

## 2026-11-05 HTTP 错误字段及 Model 详细说明

在已有未提交的 CBOR 改动上，仅调整 HTTP 失败字段和 Model 失败说明，保留已有改动。
HTTP 失败正文统一为 error_code/error_message；Model 函数非成功返回时提取失败 JSON 中的
非空字符串 error_message，与原始返回码组成说明。DCP 公开错误编号和成功正文保持原合同。
两种 ABI、说明缺失/错误类型、内部原始诊断保留和长消息上限均有回归覆盖。

通过 `DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release --regex '<所选目标>' -- --output-on-failure -j 1`
增量构建并验证以下 12 个不同目标：

- dcp_model_package_test、dcp_model_plugin_test、dcp_model_process_test。
- dcp_platform_api_service_test、dcp_platform_api_server_test。
- dcp_platform_combined_e2e_test、dcp_platform_combined_remote_e2e_test。
- dcp_platform_nested_same_instance_test、dcp_platform_nested_remote_test。
- dcp_fast_acoustic_http_combined_test、dcp_fast_acoustic_http_control_execution_test。
- dcp_fast_acoustic_postman_result_contract_test。

完整命令与环境变量见 `build/verification/http-errors-20261105/commands.json`；
初次失败与补跑输出见同目录 `{tests,consumers,acoustic,postman}.log`。
初次长消息夹具超出其 1024 字节结果额度，调整夹具额度为 8192 后模型进程测试通过；
声学测试初次缺少 cbor2/cbor-x，后续使用现有 cross-language/python 和 node/node_modules，
分别经 PYTHONPATH/NODE_PATH 指向 `build/verification/cbor-phase1-20261105/cross-language/` 下依赖后补跑。
Postman 合同发现两份示例仍使用旧字段，修正后单独补跑通过。上述最终通过结果合计 12 个不同目标，
不将中途失败或跳过计为通过。差异检查及涉及 C++ 文件 LLVM 18 格式检查通过。
未运行全仓、Debug、Sanitizer、aarch64 或仓库外客户端；未提交、部署或发布。

## 2026-11-05 CBOR 适用性审查与隔离探针

审查基线为 `bbfd5f1a`，开始时工作区干净。按用户选择，本轮只审查源码、制订方案并运行隔离探针，
不修改生产协议、源码或依赖。适用边界、迁移阻断点、分阶段验收和未决事项集中在
[work-items.md 的 C07](work-items.md#c07cbor-业务载荷适用性与迁移方案)，不作为现行设计或实施完成证据。

静态核对覆盖 contracts/protocol、transport、HTTP、Model/FastAcoustic 插件、Payload、输入快照、
运维投影与受管进程管理两端。当前源码只声明 JSON/Protobuf/Binary；从 HTTP 接纳、合同校验、
线上枚举/位图到 SQLite CHECK 均没有 CBOR 能力。未把这些扩展限制记为当前运行故障。

隔离证据目录为 `build/verification/cbor-review-20261105/`，实际执行：

```bash
python3 -B build/verification/cbor-review-20261105/run_probe.py
git diff --check
```

探针脚本从已配置 Release 的 CMakeDeps 查实际头文件，使用 nlohmann_json 3.12.0、G++ 15.2.0、
C++20 与项目统一 JSON 功能宏；先执行 LLVM 18 格式检查，再以 -O2/-Wall/-Wextra/-Werror 编译。
完整命令、源码/依赖/夹具 SHA256 见 `commands.json`，编译输出见 `probe-build.log`，
实测结果见 `probe-results.json`，断言及缺失输入失败日志分别见 `probe-assertions.log`、
`probe-missing-input.log`。这些属于可复查的本机隔离材料，不注册为生产 CTest 或新增依赖。

| 请求夹具 | 原文 JSON 字节 | 紧凑 JSON 字节 | CBOR 字节 | 相对紧凑 JSON 减少 |
|---|---:|---:|---:|---:|
| examples/FastAcoustic/Request.json | 1845 | 1065 | 848 | 20.38% |
| test/FastAcoustic/reference/Request.json | 1864 | 1080 | 860 | 20.37% |

两份夹具均通过 DOM → CBOR → DOM 相等断言。紧凑 JSON 单列比较，避免把去掉空白的收益计为 CBOR 收益。
没有计时或 RSS 测量，不能据此宣称解析更快、算法更快或端到端改善。

固定版本的行为探针另确认：

- 默认 strict 拒绝第二个尾随 data item、截断文本、整数 map 键和默认不允许的 semantic tag。
- strict 仍接受重复文本键（后者覆盖前者）、非法 UTF-8 文本、不定长数组、非最短整数和 NaN/Inf。
  非法 UTF-8 直到 dump 才报错；NaN/Inf 经 JSON 文本 dump 变为 null，证明文本转码会改变语义。
- uint64 最大值、有限 double、负零、null、binary 可经 CBOR 保留；binary 经 dump/JSON parse 后成为 object，
  因此不能用 JSON 文本往返替代类型保真验证。
- 缺失夹具返回非零，未把空选择或解析失败当成功；探针断言全部通过。
  strict 在这里检查完整消费，不代表重复键、Unicode、资源或确定性策略已满足。

实现依据核对
[nlohmann/json v3.12.0 源码](https://github.com/nlohmann/json/blob/v3.12.0/include/nlohmann/json.hpp)，
不使用新版文档新增参数推断当前库能力；标准背景见
[RFC 8949](https://www.rfc-editor.org/rfc/rfc8949.html)。

文档差异检查通过。未运行生产构建/CTest、完整业务、跨语言客户端、Global、独立 dcp-client、
Debug、Sanitizer 或 aarch64；未进行真实性能基准，未提交、部署或发布。
两个固定请求仅支持进一步试点判断，不代表全量请求分布或迁移已获收益。

## 2026-11-04 FastAcoustic文档补充与提交前复核

补齐插件设计中的组件职责、依赖、请求与字节所有权、资源初始化/排空、停止和失败码映射。
原核维护说明以最初导入提交`abf0da1ffd4143bfd04751b5203363094201ba42`的
SourceManifest和未应用补丁snapshot为原版基线；52个原件SHA256与当前来源文件及来源提交
`05a250440ed9159c1143b522f4b3e455aacc6d00`的blob一致。
当前本地编译闭包58文件为45未变、7修改、6新增；文档区分既有安全/线程修复和本轮统一输出，
补充json_in_out.cpp既有差异及未导入能力，不宣称原未定义行为或非法输入路径逐位等价。

提交前对照上一节的源码摘要，30个非文档文件没有后续变更；本次另外删除FullReference未使用的codec链接，
并校准架构/协议中的碰撞记录采集、同步checkpoint和参考工具行为。没有新增字段校验或数值修改。
针对这条链接调整，实际执行：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release \
  --regex '^dcp_fast_acoustic_http_combined_test$' -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release
git diff --check
git diff --cached --check
```

普通UID1000的已配置环境重编FullReference，实际HTTP combined消费者1/1通过，30.89秒；
日志为`build/verification/acoustic-redundancy-20261104-215439/commit-reference-consumer.log`。
链接、标准分区、头依赖和动态库门禁再次通过，见同目录`commit-dependencies.log`。
本次文档未重复运行无关套件；前节完整声学12/12及科学/生命周期结果仍对应本次生产源码。
未运行全仓、Debug、Sanitizer、aarch64或Global/Scjs完整业务；未部署、未推送。
各历史小节中的“未提交”表示该次验证结束时的状态，后续提交以Git历史为准。

## 2026-11-04 FastAcoustic删除冗余执行层与重复逻辑

本节是在算法统一输出后的进一步精简，不以迁移文件或压缩排版作为成果。
删除AcousticExecutor.h/.cpp、对应静态库目标和模块登记，以及AcousticExecutionOptions/AcousticExecutionResult。
Plugin直接拥有ThreadPool并调用FastAcousticBinary；算法直接填入唯一统计对象，删除两次统计转抄。
容量只保留PublishedLimits中的发布事实，不再长期保存第二份maxRunning。
Main以同一逻辑身份常量查身份，只在describe分支构造描述对象，正常启动删除两次无用临时构造。

算法侧将两套阶段optional计时改为一个阶段起点；已有encodingStarted继续表达当前阶段。
事件/碰撞的分组终点、周期检查点及记录输出共用BinaryGroups，原检查次序和次数保持。
删除声线分支的重复发射角写出；显式ResultParts不再先建立随后丢弃的默认集合。
独立decoder删除两处已被“等于已验证请求频率数”覆盖的检查、未使用返回值；
TL和坐标复用现有有限double扫描实现，不新增字段校验。
插件不新增或重复检查物理参数，参数合法性留给调用端和算法原核。

科学FullResult测试、串行参考仅链接core+codec，已退出Plugin API/宿主依赖。
原有额度、停止/期限、编码取消及恢复场景迁入真实Plugin集成测试，失败统计用已有日志核对；
没有复制测试版Executor、没有增加生产测试接口。集成测试保留原dcp_fast_acoustic_executor_test名称供既有选择器使用，
该名称不代表仍有Executor生产目标。

证据根为`build/verification/acoustic-redundancy-20261104-215439/`，实际执行：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release \
  --suite fast_acoustic -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release
python3 -B test/scripts/test_target_dependencies.py
python3 -B test/scripts/test_acoustic_format_benchmark.py
git diff --check
```

- 正式Release重编和完整声学套件12/12通过，118.90秒，见`module-tests.log`；
  普通UID1000、独立网络。科学值、固定字节、三种真实HTTP拓扑、错误分类及资源生命周期继续通过。
- Plugin集成验证精确额度、少一字节、解析前停止、编码首片后取消/期限、失败无正文、
  求解/编码耗时日志、实际线程及同池恢复；语义未因删除中间层丢失。
- 实际标准分区、JSON功能面、禁链、头闭包、独立链接及动态库门禁通过，见`dependencies.log`。
  依赖门禁脚本54项、性能工具脚本14项通过；未以放宽已有依赖边界补编译。
- 七个自有文件通过`scripts/verify.py format`，两个算法维护文件通过
  `clang-format-18 --dry-run --Werror`；精确命令见`format.log`，差异空白检查通过。
- 真实算法编码探针按收窄后的Reference编译/链接闭包重新构建，命令见`probe-commands.json`。
  TL/Event/多结果各20次冒烟通过，正文与`acoustic-native-output-20261104-000415/`封存结果逐字节相同。
  仅作为接线及字节回归，不作为受控性能改善结论；精确预留仍保留。
- 未运行全仓、Debug、Sanitizer、aarch64、Global/Scjs或独立dcp-client验收；未提交、未部署。

## 2026-11-04 FastAcoustic算法统一输出、插件透传

最终范围按用户明确选择：保留acoustic_raw_v1及现有11类结果，算法提供FastAcousticBinary统一出口，
插件仅适配线程额度、字节额度、停止/期限、公共失败码和移动交付。科学提取、ResultParts、模式/可用性、
TL后处理及编码全部归resources/fastaf，不再由插件执行器访问Event/Ray/Arrival等字段。
六套中间Record及测试专用标签删除；不以压缩行数作为职责整改证据。

算法core和新增纯format目标均保持C++17；纯format仅依赖STL，独立decoder只链接format。
插件不再链接codec，原Format/Request/Serialization三个插件头删除且无转发头。
公共格式命名空间改为fast_acoustic_result；这是C++源码接口变化，现有仓库消费者已同步，线上正文不变。
算法checkpoint仅在调用线程的原检查点同步执行，保留异常类型和失败统计，不中断已开始的原核工作。
只修改仓库内算法维护副本，未修改Global正式上游。

证据根为`build/verification/acoustic-native-output-20261104-000415/`。实际命令：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release \
  --suite fast_acoustic -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release
python3 -B test/scripts/test_target_dependencies.py
python3 -B test/scripts/test_acoustic_format_benchmark.py
python3 -B build/verification/acoustic-native-output-20261104-000415/compare-encoding.py
git diff --check
```

- 正式Release重编及完整套件12/12通过，128.15秒，普通UID1000和独立网络，见`module-tests.log`。
  覆盖全部结果的科学断言、独立字段/字节夹具、取消/期限/恢复和三种真实HTTP拓扑。
  新增两个仅链接算法库的入口测试，验证完整TL字节、精确额度、检查点异常原样传播、失败恢复与非法线程/模式；
  插件增加null根回归，保证线程适配不把非法根变成对象。
- 实际标准分区、JSON功能面、禁链、头闭包、独立测试链接和动态库检查通过，见`dependencies.log`。
  门禁脚本54项、性能工具脚本14项测试通过；纯format可用不意味着decoder可引入core/JSON/Eigen/framework。
- 13个自有C++文件由`scripts/verify.py format`检查，7个外部维护文件由
  `clang-format-18 --dry-run --Werror`检查；精确清单和命令见`format-files.txt`及`format.log`。
- 当前算法编码及独立格式探针按正式Release闭包编译，命令见`probe-commands.json`。
  small/large/multiple格式探针各20次冒烟通过。算法编码对照最初Record版的封存程序，
  五轮交错、每路径100次，TL/Event/多结果正文均逐字节相同；原始样本见`performance-summary.json`。
  Event各轮p50未持续回退，TL/多结果存在明显单轮波动；不据此宣称性能改善或HTTP端到端提升。
  原程序源码及编译命令来自`acoustic-native-encoding-20261103-234055/`，并非旧BTL/BAC基线。
- 首次统一构建因测试遗漏算法Writer头而失败，日志保留为`module-tests-build-failure.log`；
  修复后重新构建并完成上述全套，失败不计作通过。旧BTL1/BAC1基线仍缺失，未重测旧格式对照。
- 未运行全仓、Debug、Sanitizer、aarch64、Global/Scjs或独立dcp-client验收；未提交、未部署。

## 2026-11-03 FastAcoustic删除中间Record（中间阶段，已由上节统一出口替代）

删除生产六类Record、79个字段标签及VisitRecordFields/RecordBytes/ReadRecord/WriteRecord接口。
编码直接读取原核字段，以相邻同型标量组写出；解码器按0/4/8偏移读取声线描述信息。
AcousticResultFormat.h从297行缩至69行，保留枚举、RequestContext、额度及固定记录宽度。
线上11类结果的布局与语义不变，C++源码级Record接口移除；现有仓库消费者同步迁移。
测试复用compact/records.json读取科学字段，不复制六套模型；原有198项断言保留。
历史合成Record性能探针及专属命令退役，保留真实EncodeAcousticResult和TL/多结果格式探针。

此中间阶段仅消除了重复模型，仍由插件维护科学字段，因此未达到职责目标。
用户随后明确要求保留现有协议、由算法提供统一输出；最终实现和证据见上节，不沿用此阶段作为完成结论。

证据根为`build/verification/acoustic-native-encoding-20261103-234055/`，实际执行：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release \
  --suite fast_acoustic -- --output-on-failure -j 1
python3 -B test/scripts/test_acoustic_format_benchmark.py
python3 -B scripts/verify.py format \
  src/plugins/FastAcoustic/AcousticExecutor.cpp \
  src/plugins/FastAcoustic/AcousticResultCodec.cpp \
  src/plugins/FastAcoustic/AcousticResultCodec.h \
  src/plugins/FastAcoustic/AcousticResultFormat.h \
  test/FastAcoustic/unit/AcousticRecordTestSupport.h \
  test/FastAcoustic/unit/AcousticResultCodecTest.cpp \
  test/FastAcoustic/unit/FullResultTest.cpp
git diff --check
```

- 正式Release重编及完整FastAcoustic套件12/12通过，131.16秒，见`module-tests.log`。
  普通UID1000和独立网络，覆盖科学结果、实际HTTP三拓扑、独立字节消费者及Postman合同。
- 性能脚本14项测试通过；退役参数在副作用前拒绝，历史报告仍可读取。
  七个改动C++文件的LLVM18格式和差异空白检查通过，见`format.log`。
- 正式编码探针前后使用相同Release编译参数；命令见`baseline-commands.json`、`candidate-commands.json`。
  五轮交错、每路径100次的TL/Event/多结果输出均逐字节一致，见`compare-encoding.py`和`performance-summary.json`。
  各轮p50比值的中位数依次为1.008/0.967/1.018，峰值RSS比值约1.00；单轮存在明显波动，
  未据此宣称性能改善或端到端提升，原始样本完整保留。
- 旧BTL1/BAC1基线产物仍缺失，未重测旧格式对照；未运行全仓、Debug、Sanitizer或aarch64。
  未提交、未部署，未修改算法原核输出接口。

## 2026-11-03 FastAcoustic仅输出binary与重复校验收敛

最终范围：FastAcoustic接入、公开输出能力、示例/Postman消费者、对应测试和现行文档。
输入仍为原物理JSON，成功结果仅为acoustic_raw_v1 binary；Accept: application/json在执行前返回406/106。
删除JSON结果构建、手写writer及输出选择字段；复用公共ExecutionCode/ExecutorOutcome，直接持有线程池。
11类binary结果、固定字节布局、科学数值和独立消费者保留，Model及公共多编码协商未修改。
示例的旧--format参数移除，旧JSON结果调用者需要改用binary。

重复规则按已有保证收敛：请求根对象、ResultFormat与ResultParts空集合在请求合同内检查；
操作/输出编码由框架接纳，Plugin不再复核；选中TL已保证单频。
首次完整计长及256MiB额度保证集合数量和累计终点可用u32表示，因此删除10处Count范围复核、
写出阶段三处累加溢出复核和源场重复乘法检查，仍显式写出u32。
保留首次计长防溢出、实际字节额度/完整写出、停止检查，以及原核尚未保证的正声源数和有限坐标/发射角。
多项输入同时非法时，错误诊断可能先来自ReadRequestContext，仍为输入错误。

证据根为`build/verification/acoustic-simplify-20261103-215334/binary-only/`。最终实际命令：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release \
  --suite fast_acoustic -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release
python3 -B test/scripts/test_acoustic_format_benchmark.py
```

- 正式Release消费者重编后完整套件12/12通过，109.50秒，见`module-tests-final.log`。
  普通UID1000、独立网络及受限DAC能力；三拓扑验证发现能力仅binary、JSON Accept返回406且不产生求解日志/快照。
  17项完整结果科学测试覆盖11类结果、原核数值、精确额度/少一字节、取消/期限及恢复；新增实际坐标和EigenRay点字段对照。
  独立Python/C++消费者、HTTP消费者及Postman合同继续通过。前一版12/12、109.64秒见`module-tests.log`，不替代最终复验。
- 20项性能工具脚本测试通过；14个存续C++改动文件经`scripts/verify.py format <文件清单>`通过，
  见`format-final.log`，`git diff --check`通过。
- 目标标准分区、JSON功能面、禁链、实际头依赖、独立链接及动态库门禁通过，见`dependencies.log`；
  后续仅删运行时分支，依赖未再改变。
- 手动旧/新格式探针的完整编译入口因缺少`build/verification/dar1-20261102/baseline-artifacts/release/compile_commands.json`
  失败，原日志保留为`format-probes-build.log`。随后沿用正式Release编译及链接参数，当前dar1、
  dar1_record、EncodingBenchmark三个探针编译及20次样本冒烟通过，实际命令与输出见`current-probes/`；
  未伪造旧基线，未将冒烟当作受控性能结论。

精确预留的保留依据来自本任务较早、仍含JSON能力的封存版本：删除计长改为增量增长后，
Event/多结果p50为基线2.73/6.23倍，VmHWM增加52%/45%，该候选已撤回；
恢复一次预留后的多结果五轮交错复测峰值内存持平，耗时变化在噪声范围。
原始对照、拒绝候选及摘要在上级证据目录，不能冒充最终binary-only代码的端到端性能。
JSON DOM实验仅为中间选型证据，最终不保留任何JSON结果编码路径。

未运行全仓、Debug、Sanitizer、aarch64、外部Global/Scjs或独立dcp-client验收；未部署、未提交。

## 2026-11-03 声学生产编码链精简（第一阶段历史，后续已删除JSON输出）

本轮仅修改 FastAcoustic 结果编码实现、内部前置条件、对应测试和现行文档。生产不再解码自产 binary，
JSON 不再借 binary 计长验证原核结果；删除已由成功原核运行建立的数组形状、有效记录范围和 TL 有限值复核。
保留编码计长/位宽/额度/完整写出/停止，以及原核尚未保证的正声源数和有限坐标、发射角约束。
不改原核公式、线程池、线上布局、消费者校验或 Model。

本轮实际命令及结果：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release \
  --regex '^dcp_fast_acoustic_(core|full_result|result_codec|executor|full_consumer_contract)_test$' \
  -- --output-on-failure -j 1
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release \
  --regex '^dcp_fast_acoustic_http_combined_test$' -- --output-on-failure -j 1
python3 -B scripts/verify.py format \
  src/plugins/FastAcoustic/AcousticExecutor.cpp \
  src/plugins/FastAcoustic/AcousticResultSerialization.h \
  test/FastAcoustic/unit/FullResultTest.cpp
git diff --check
```

- 正式测试入口增量构建所选消费者，第一组 5/5 通过，1.35 秒；覆盖原核、执行器、双格式科学结果、
  独立 codec 及外部消费者。既有同一 native 快照的 11 类结果/多模式用例新增两格式精确额度成功与少一字节失败，
  并比较完整正文；原有停止/期限、恢复、特殊科学值、截断/坏包拒绝继续通过。
- 第二组在普通 UID 1000、独立网络空间运行，重链接正式 dcp_plugin_acoustic，真实 HTTP combined 交付
  1/1 通过，28.24 秒。未将该结果外推到本轮未执行的其它拓扑。
- LLVM 18 格式检查与 git diff --check 通过。静态核对 AcousticExecutor.cpp 已无 Decode 调用，
  BinarySize 仅由 EncodeBinary 调用。
- 未运行全仓、Debug、Sanitizer、aarch64 或性能基准；本轮不量化加速幅度。未部署、未提交。

## 2026-11-03 Model 迁移范围收敛

当前 `plugin import/export` 仅支持 Model。移除 acoustic 的归档资产收集、程序复用、兼容性比较、离线补装及其事务分支；
声学仍通过原有 DCP 全量安装、组件 install/uninstall、verify、enable/disable 和启停入口管理。
`export --all` 仅枚举 Model，兼容 `--type model`；显式声学实例、`--type acoustic` 和旧声学迁移包均拒绝。
Model 的默认名称、编号/16份上限、批量处理、归档链接及请求暂存恢复规则保留。

证据根为 `build/verification/plugin-transfer-model-only-20261103/`，精确命令及范围见 `commands.json`。
实际执行：

```bash
DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release \
  --regex '^(dcp_model_.*|dcp_plugin_instance_setup|dcp_platform_application_config_command|dcp_scripts_(package_install|deployment_control|dcpctl_output|python_compat|watchdog|component_packages|dcpctl_status|start_stop|plugin_transfer))_test$' \
  -- --parallel 1 --output-on-failure
```

结果 15/15，216.30 秒，见 `ctest.log`，包括：

- Model-only 迁移专项 25 项：拒绝声学包且不执行包内程序，非 Model 导出不创建目录；
  保留元数据、资源和链接、自动命名、旧别名、16份上限及双导入/扫描竞争。
- 部署控制 53 项、输出 39 项、Python 兼容 8 项，以及既有组件安装 157 项。
- 正式全量包重新生成并安装至两个临时根，目录只导出/导入两个 Model；
  声学导出与旧包导入拒绝后，其程序、配置和清单不变，原生声学 verify 仍通过。
  默认导出经普通卸载保留、根外输出经安装根 purge 仍保留。
- 原有内置声学 HTTP 及多拓扑场景、组件安装/卸载、看门狗监督、原生 Model 和配置描述消费者。
- `git diff --check` 退出 0。本轮未修改 C++/CMake，选择入口报告 `ninja: no work to do`；
  运行包由正式组件系统测试按最终脚本重新打包。

本节是当前收敛后的完成证据。下面包含声学迁移的早期记录仅解释历史过程，不能作为当前支持能力。
本轮未执行全仓、Debug、aarch64、Sanitizer 或跨真实主机验证，未部署、未提交代码。

## 2026-11-03 插件迁移早期验收（历史，包含已移除的声学迁移）

本轮引入 model/acoustic 独立迁移包、元数据自动命名、客户端重复确认及每个 plugin_id 的 16 份实例上限。
每实例一个归档，默认输出到安装根 exports/ 的时间戳目录；缺失声学组件只在全部受管进程停止后补装。
Model 的 model_version 缺失默认 1.0，不再回退 version；原始包元数据保持不变。

已直接运行以下 Python 合同测试，均退出 0：

| 实际命令 | 结果与边界 |
|---|---|
| python3 -B test/scripts/test_plugin_transfer.py | 32/32；双导入和扫描/导入竞争最后名额、对侧卸载残留配置隔离、本类型坏配置拒绝、跨类型名称占用不覆盖、安全展开、包根链接往返、原始包业务plugin.json保留、导出中断清单、两类型独立导出、默认/自定义目录及清单、Model 自动命名/旧别名/16份/往返、声学资产复用/离线补装/冲突/16份、配置发布失败及 manifest/config/commit 三个进程中断点恢复、新实例不继承残留启用意图。原生描述和 ABI 检查采用受控夹具，不替代正式二进制集成 |
| python3 -B test/scripts/test_package_install.py | 157/157；保留既有组件归属、安装、配置和 Model 导入/扫描事务回归，移除早期批量大归档草稿测试，由独立迁移包测试替代 |
| python3 -B test/scripts/test_deployment_control.py | 50/50；含客户端确认重试、拒绝跳过、EOF/非交互、--yes、跨类型导出选择、批量失败继续及既有维护边界 |
| python3 -B test/scripts/test_dcpctl_output.py | 38/38；含导出绝对目录、部分失败非零退出、跳过统计、JSON 单文档和非法选择提前拒绝 |

新测试注册为 dcp_scripts_plugin_transfer_test；选择正则必须显式包含 plugin_transfer，不能沿用遗漏该目标的旧计划正则。
正式组合验证证据位于 `build/verification/plugin-transfer-20261103/`，精确命令、环境与日志索引见
`commands.json`，非空选择见 `selected-tests.log`：

| 正式验证 | 结果与证据 |
|---|---|
| `DCP_BUILD_JOBS=2 ./scripts/build.sh release` | 退出 0；`build-final.log`。原生摘要、版本解析和最终 Model 包目录描述均已编译 |
| `scripts/ci/run-isolated-tests.py release` 执行上述 15 项精确选择 | 15/15，173.47 秒；`ctest-final.log`。普通 UID、独立网络空间，覆盖真实全量包安装、两安装根混合迁移、声学缺组件补装、默认导出保留及根外目录清除隔离 |
| 迁移与 Python 兼容补验 | 2/2，1.32 秒；`ctest-supplement-final.log`。迁移内含最终 32 个用例，包括两个导入及扫描/导入争夺最后名额的实际文件锁竞争；32 项中的原生描述/ABI 仍使用受控夹具 |
| `check-target-dependencies.py --build-dir build/release` | 退出 0；`dependencies-final.log`。标准分区、JSON 功能面、禁链、实际头依赖、独立链接及动态库 |
| `verify.py format` 选择本次 10 个手写 C++ 文件 | 退出 0；`format-final.log` |
| `python3 -B scripts/build/package.py release` | 退出 0；`package-final.log`。最终工具已纳入全量包 |

首轮 `ctest.log` 保留真实 Model 描述缺少 model_dir 的失败；原生字段及相对路径消费者回归补齐后，
`ctest-affected-final.log` 又定位系统夹具将已解引用的源副本误当软链接的断言，现已按源形态比较。
最终 15 项复验和两项补验均通过，不将前述失败计为通过。
本轮未覆盖全仓、Debug、aarch64、ASan/TSan、跨真实主机或生产部署；临时双安装根验收不外推这些范围。


### 按类型导出增量

上述迁移验收后新增 `dcpctl plugin export --all --type model/acoustic`。
仅允许与 export --all 配合；未指定类型保持全类型，空匹配报错且不创建目录。
实际执行 `DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release --regex '^dcp_scripts_(deployment_control|dcpctl_output|python_compat)_test$' -- --parallel 1 --output-on-failure`，
3/3 通过，1.07 秒；日志 `build/verification/plugin-transfer-20261103/type-filter-tests.log`。
部署控制内部 52 项、输出内部 39 项和 Python 兼容内部 8 项均通过；
新增选择范围、参数拒绝和空结果测试，未重复无关原生与系统场景。

## 2026-11-02 单一 Accept 格式选择精简验收

删除 HttpAccept.cpp/.h、OutputEncodingPreference、quality 和偏好数组；HttpServer 复用已有媒体类型映射，
Job/Node 只传 requestedOutputEncoding，Node 复用 ResolveOutputEncoding 校验支持集合并冻结本次编码。
Accept 缺失或单个 */* 使用操作默认值；单个明确媒体类型选择对应格式，首尾空白及大小写差异有效。
空值、多值、q 或其他参数、其他通配、未知或操作不支持的类型统一返回 406，不启动计算。
Content-Type 输入规则、执行绑定校验、声学正文布局、原核和线程池未改动。

本轮证据独立保存于 [accept-single-20261102](../build/verification/accept-single-20261102/)；
baseline/ 保留本轮触及文件的已有内容，delta.patch 与 source-manifest.json 记录本轮差异及摘要，不覆盖前一阶段证据。

| 验证范围 | Debug / Release 实际结果 |
|---|---|
| 正式构建与最终可执行文件增量链接 | 均通过，见 *-build.log、*-final-build.log |
| HTTP 接收、发送、依赖及 Job | 各 4/4，通过 *-transport-tests.log |
| 路由及 Node 单编码选择 | 各 2/2，通过 *-selection-unit-tests.log |
| 真实 HTTP 服务、三声学拓扑、依赖规则 | 各 5/5，通过 *-http-selection-tests.log；含明确 JSON/Binary、缺省、OWS/大小写、空值/重复头/列表/参数拒绝及不执行断言，另有 Protobuf 单输出默认与显式选择 |
| 真实依赖闭包、目标分区与禁链 | 两配置均通过，见 *-dependencies.log |
| LLVM18 格式与差异检查 | 10 份本次 C++ 文件格式通过，git diff --check 通过 |

实际命令如下，mode 分别取 debug 和 release；三个选择分批执行，共各 11 个 CTest 目标：

```sh
DCP_OFFLINE=1 DCP_BUILD_JOBS=1 ./scripts/build.sh <mode>
DCP_BUILD_JOBS=1 python3 -B scripts/run_tests.py <mode> \
  --regex '^dcp_platform_(api_(server|sending|dependency)|job_service)_test$' -- --output-on-failure -j 1
DCP_BUILD_JOBS=1 python3 -B scripts/run_tests.py <mode> \
  --regex '^dcp_platform_(api_route|node_directory)_test$' -- --output-on-failure -j 1
DCP_BUILD_JOBS=1 python3 -B scripts/run_tests.py <mode> \
  --regex '^dcp_(platform_api_service|scripts_target_dependencies|fast_acoustic_http_(combined|control_execution|multi_node))_test$' \
  -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/<mode>
python3 -B scripts/build/cache_lease.py --run build/<mode> -- \
  cmake --build build/<mode> -j1 --target dcp_platform
```

本轮未重跑客户端 npm、编解码性能或 Sanitizer；对应实现未改动，前一阶段结果保留其原始范围。
未覆盖全仓、ARM、多机实网；未部署或发布。下节含 q 协商的结果属于简化前阶段，现行 HTTP 行为以本节和 API README 为准。

## 2026-11-02 单接口双表示与紧凑结果阶段验收（Accept 精简前）

该阶段接口为同一个`/calculate`，输入`Content-Type: application/json`，以`Accept`选择`application/octet-stream`或`application/json`。
紧凑binary按实际请求和固定profile解释；3×5 TL正文恰好120B，无公共包头、目录或类型标签。
JSON从同一次原核结果直接增量写出。两者共用Executor和常驻池，不改数值公式、线程池机制或Model ABI；内部RPC为17。

本轮基线、失败、复验与最终产物均保存在[独立证据目录](../build/verification/acoustic-two-format-20261102T112208Z/)。
`baseline-source/`、`baseline-manifest.json`保存开工时69份已有改动；历史DAR1证据保留，不覆盖为新格式证据。
当前协议见[prepared-field-protocol.md](prepared-field-protocol.md)，该阶段字段表可由`git show b89bf3d9:docs/dar1-layout.json`读取；当时正文没有DAR1 magic，旧表现已退役。

| 范围 | 实际结果及证据 |
|---|---|
| 正式构建与受影响套件 | Debug/Release正式构建通过，各99个CTest目标均已选择并实际运行。中间失败按下文修复；最终影响范围5/5增量复验均通过，见`source-final-{debug,release}-{build,tests}.log`。不将中间98/99写成整轮通过 |
| 公共合同与内容协商 | 默认/通配/q/排除/空列表/空参数/参数顺序、406/415、版本冻结、单输出Model、根/子调用、严格已选编码及RPC往返均有回归。`source-final-*-tests.log`与`final-mask-*-tests.log`保留具体选择 |
| 科学与固定字节 | 同一次native run对两writer的11类结果逐值/记录对照；13模式、别名、多源/多频、阵列、状态/合法空、NaN/Inf、取消/期限/精确额度。7组compact独立夹具加12组独立手工字节，Python/C++共19类、全截断边界通过 |
| HTTP三拓扑 | 两配置的combined、control_execution、multi_node均通过；覆盖同URL两种Accept、大于32MiB正文、CL/chunked、连接复用、期限/断连后自然退出及恢复，见两轮完整套件日志 |
| 独立消费者 | Python HTTP38场景＋完整客户端7场景通过；四处真实Postman脚本40个二进制/JSON数值及拒绝场景通过。关联TAR第二成员写入和发布失败保留旧完整归档 |
| 外部C++桥 | 最终`external-cpp-final`：16/16协议，两拓扑各14场景、1e-3dB对照及全部进程退出0。Global `.h/.cpp` SHA256前后与冻结值一致；具体命令/exit见`external-cpp-final-launch.json` |
| 包与依赖 | 两配置组件包/基准脚本2/2通过；安装脚本157项及依赖规则单测此前通过且后续修改未影响。两配置真实头闭包、JSON功能面、C++20/17、禁链和动态库门禁通过，见`source-final-*-{packages,dependencies}.log` |
| ASan/UBSan | 最终9/9通过：codec、两格式同核科学、执行器、生命周期、HTTP、Job/Node和传输codec。检测保持开启，只使用已有BrpcLeak.supp，未新增抑制；见`source-final-asan-tests.log` |
| 格式与静态分析 | LLVM18：76份本次自有C++格式通过，最终diff检查通过。7个定向编译单元已分析，错误修复后两份增量复验通过；第三方诊断不计作自有错误，见`tidy-scoped.log`、`tidy-accepted.log`与`format-final.log` |
| dcp-client | `npm run verify`：166项、158通过、8既有跳过，类型检查和构建通过。normal/slow本地模拟、真实Windows BFF→WSL DCP、原文透传/错误/下载/请求快照均通过。raw成员120B、JSON361B原文保存，标准tar独立读取关联包 |

客户端证据及逐文件备份位于`D:/workspace/dcp-client/.tmp-acoustic-raw-json-20261102-192348/`；
完整JSON解析前限额8MiB，超限只显示前1024字节，树限2000节点/8层，binary仅生成有界预览。
完整响应仍保留供原始下载；预览限额不是进程RSS硬限。

### 实际执行入口与失败记录

初次正式构建使用`DCP_BUILD_JOBS=2 ./scripts/build.sh debug`及`release`。
两配置完整99目标选择命令如下（将mode分别替换为debug/release）；最后按影响范围增量复验，不重复无关已过测试：

```sh
python3 -B scripts/run_tests.py <mode> --suite contracts --suite platform \
  --suite plugin_framework --suite transport --suite model --suite fast_acoustic \
  -- --output-on-failure -j 2
python3 -B scripts/run_tests.py <mode> \
  --regex '^dcp_(transport_execution_codec|platform_api_service|fast_acoustic_(executor|full_result|result_codec))_test$' \
  -- --output-on-failure -j 1
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/<mode>
```

`run_source_validation.py`及`source-final-command-results.jsonl`记录最终每条实际命令、退出码、耗时及日志；
该最终构建每树使用1编译任务。组件包默认端口被既有服务占用，因此用独立user/net命名空间并保持UID1000，
启用lo后drop DAC override/read_search再运行，未停止现有服务。最终外部桥同样隔离。ASan树经cache_lease重配/重编，
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`，UBSan保持halt_on_error及堆栈。

以下中间失败均保留原日志：

- 握手拒绝夹具缺少正式选定编码，补齐有效绑定后保留原回调/捕获释放断言；3目标复验通过。
- 纯codec测试错误包含executor私有JSON writer，移动对应测试到FullResultTest，未放宽依赖门禁。
- 当前预编译Protobuf库与instrumented生成代码组合对新增repeated enum的合法本地Serialize/Parse产生容器注解诊断，
  `protobuf-roundtrip/`保存正常往返最小复现。内部有限能力集合改为scalar `output_encoding_mask`（Json/Protobuf/Binary三位），
  0/未知位/缺默认位均拒绝；公共值和HTTP仍是集合。不关闭检测、不增加抑制，最终9项Sanitizer通过。
- 新增缺默认能力位用例发现RPC解码边界漏拒，已补齐。掩码完整套件的98/99及后续2/2、5/5复验日志均保留。
- Codec不存在的枚举0哨兵改为数值排序边界，协议解析显式处理缺失值，统一声明/实现参数名；定向tidy错误消除。
- 安装/组件脚本旧解码调用仍依赖自描述正文，已改为从关联TAR读取实际请求并比较，未放宽1e-3dB容差。
- 外部未知ResultParts现在由独立消费者先拒绝，另以SSP.Thorp类型错误覆盖真实HTTP400；旧失败现场保留。
- 既有文档“未知AttnUnit返回400”与原核回退行为不符，本次只纠正文档，未修改原核单位解析。

### 最终性能口径与对照

最终只使用[performance-final/final-results.md](../build/verification/acoustic-two-format-20261102T112208Z/performance-final/final-results.md)、
`20261102-221320-summary.json`与`build-manifest.json`；早期`performance`与`performance-records`保留为中间诊断。
WSL2/x86_64、Intel Core Ultra 9 285H、GCC15.2、正式Release `-O3 -DNDEBUG -std=c++20`，固定CPU0；
三轮受控交错，每进程16预热，大样本200次、小样本4000次。51进程样本完整，测后13项源码/库摘要未变；
独立`gate-decision.json`复判exit0，>=1MiB TL的encode/decode/total p50/p95均无两轮>5%退化。

| 相同逻辑数据 | 当前raw字节 | total p50三轮减少 | total p95三轮减少 |
|---|---:|---|---|
| 512×512 TL，对照旧BTL | 2,097,152 | 19.59% / 21.32% / 19.47% | 38.60% / 50.12% / 6.71% |
| TL＋源场＋坐标，对照旧BAC | 4,202,557 | 77.75% / 79.86% / 80.92% | 60.39% / 70.44% / 72.66% |
| 8192条Event，对照旧BAC | 2,211,848 | 43.59% / 50.48% / 44.50% | 37.15% / 42.91% / 46.04% |
| 32768条Arrival，对照旧BAC | 1,572,872 | 51.29% / 51.23% / 58.20% | 44.67% / 66.20% / 59.55% |

没有宣称所有阶段更快：3×5小TL从旧132B变120B，但total p50增加239–553.5ns；
Event编码p50稳定慢60.91%–76.00%，Arrival慢156.64%–188.08%，其完整prepare/encode/decode成本改善。
记录双方每轮从共同Record输入开始，旧列构建、析构进入total；首轮漏计整理的数据不作为最终对照。
TL/复场合成整理探针单列，不将分位数相加冒充每次total；请求解释成本已进入每次codec total。

JSON单列，不套BTL门槛。2MiB TL的JSON为4,752,186B，三轮total p50约53.38–65.52ms，
独立进程峰值RSS约37,000KiB；raw约0.278–0.290ms、12,416KiB。多结果JSON为11,425,353B、
p50约144.23–159.35ms、74,216KiB，raw为4,202,557B、约0.587–0.658ms、20,620KiB。
这里包含JSON消费端完整DOM和回填；不是HTTP或物理解算端到端延迟，也不能外推服务RSS硬限。
全部阶段绝对分位、context、bytes、VmHWM与样本量见`phase-results.csv`及`final-results.json`。

最终探针的实际命令记录在`performance-final-{compile,run}-command.json`，核心入口为：

```sh
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-two-format-20261102T112208Z/performance-final --compile-only
# 正式计时前已停止本任务全部编译/测试/服务；同目录执行run-only、CPU0、三轮。
```

### 未覆盖环境

实际浏览器DOM/点击/截图未覆盖：Browser Use及Computer Use初始化均因宿主
`CreateProcessSecurityEnvironment failed (0x80070001)`失败，未安装替代浏览器或扩大权限。
`ui-browser-blocker.md`保留原始诊断；helper、mock与真实HTTP不能代替浏览器实点证据。
aarch64、GCC13全依赖、跨物理机网络、正式Global/Scjs环境准备与最终业务文件未验收。
本轮仅临时前缀安装/组件包验证，未部署或发布，未提交；所有自建验收服务均已停止。

## 2026-11-02 声学职责与 DAR1 迁移验收（历史带目录格式）

基线为 843b2b4fd4428ff17c7fdcd293f80ca3d4366e6d，旧源码、Release 真实编译参数、产物摘要及
独立重编的旧原核/codec 保存在 build/verification/dar1-20261102；历史产物没有被新产物覆盖。
本轮同时迁移 DCP 与 D:/workspace/dcp-client，保留客户端会话前已有改动，逐文件备份/摘要位于
客户端 .tmp-dar1-migration-20261102-000933。当前结果不向旧 BTL1/BAC1 消费者提供兼容回退。

| 实际入口与验证范围 | 结果与证据 |
|---|---|
| DCP_BUILD_JOBS=2 ./scripts/build.sh debug / release | 两配置通过；final-debug.log、final-release.log。后续 constexpr 命名及 codec 优化通过受影响目标重编并重链正式插件 |
| python3 -B scripts/run_tests.py <mode> --suite fast_acoustic -- --output-on-failure -j 2 | Debug/Release 各12/12，含三种真实HTTP拓扑、消费者、Postman四脚本、线程池及科学对照；final-*.log |
| 编码中停止、期限与新代求解恢复 | 两配置 full_result/executor 复验通过；encoding-stop-*.log、restart-*.log。停止检查发生在部分正文已写入后，失败仅保留失败分支，同池后续可用 |
| 独立 DAR1 字节与原核科学对照 | 四份手工struct字节夹具；TL/复场、宽带多源/多频、声线/到达/事件/碰撞逐值与直接原核对照；FullResultTest、AcousticResultCodecTest。到达/本征轨迹保留合法NaN、空结果和未留存状态 |
| python3 -B scripts/run_tests.py debug --suite plugin_framework --regex host_lifecycle | 1/1，覆盖宿主初始化失败/抛异常回滚、真实退出与重启；host-lifecycle.log |
| python3 -B scripts/ci/check-target-dependencies.py --build-dir build/<mode> | 两配置通过，实际编译头闭包、C++17/20分区、JSON宏、禁链、独立链接和动态库；dependencies-*.log。门禁51个正反例通过 |
| scripts/run_tests.py <mode> --suite scripts --regex '(component_packages|package_install|target_dependencies)' | 两配置安装包及门禁通过。组件包首轮固定8720端口被既有服务占用，保留失败日志；在独立user/net命名空间补验均通过（Debug174.16秒/Release126.40秒）；packages-*.log、components-net-*.log |
| Global 真实 C++ 外部桥 | 封存原桥摘要后重新编译：17项动态端口协议、combined/control_execution各13真实场景通过、进程退出0，桥.h/.cpp摘要不变。原8710端口占用后使用独立网络空间，不停止已有服务；build/verification/dar1-external-20261102-cpp-9f1c |
| 定向 ASan/UBSan | core/allocation/thread_pool/executor/full_result/result_codec六目标通过，detect_leaks=1，未增加抑制；asan-acceptance.log。编码中取消/期限、新代合法求解、优化有限值扫描分别复验通过；restart-asan.log、finite-tl-asan.log |
| LLVM18 格式/静态分析 | 自有实现、直接消费者及科学测试通过；quality.log、tidy.log，外部三消费者使用真实compile-db另验。测试宏和按固定kind集中组织的switch保留提示级复杂度告警，不为指标新增间接层；既有框架头命名提示不扩大改动 |
| Python/Postman 最后边界复核 | 补齐与C++相同的INT_MAX包头计数上界，full_consumer_contract/postman_result_contract两项通过；python-postman-final.log |
| 客户端 npm run verify | Node22.23.2，类型检查+161项测试中153通过/8原有平台跳过+Vue构建；dar1-final-verify.log。四份跨语言golden全部通过 |
| 客户端模拟与真实服务 | 既有Postman normal/slow simulation通过；Windows BFF HTTP客户端到隔离WSL Release DCP通过：TL200字节、显式坐标992字节、400/404/415及进程退出0；客户端normal-final、slow、real-*日志。BFF实现保持原始字节透传 |

上述 DCP 日志相对于 build/verification/dar1-20261102，客户端日志相对于其会话证据目录。
本轮 Sanitizer 未观察到检测器错误，Conan共享依赖未完整插桩；真实系统资源耗尽导致snapshot线程创建失败没有专项注入，
其余部分构造失败由ThreadPool和宿主故障初始化回归联合覆盖。未执行全仓全量、aarch64实机、GCC13全依赖、
跨机器网络及正式Global/Scjs环境准备/最终文件业务；不将这些环境标记为通过。未提交、部署或发布。

性能门禁：首轮2MiB TL解码三轮稳定退化15%–17%，保留全部失败测量；定位到重复标量边界检查后，
在完整TL段长度已校验的前提下批量归约IEEE754有限值。正负无穷、quiet/signaling NaN拒绝与
signed zero、次正规数和最大有限值保持已由两配置及ASan复验。相同夹具受控复测的大数组门槛已通过；原始失败报告保持原文。随后生产复场改为每4096个复数借用标量数组写出，固定记录仅在栈上按字段编码单条后追加；两配置与ASan的受影响4项分别复验通过（direct-write-*.log、asan-consumer-final.log）。

### 最终性能比较与边界

运行入口为 test/FastAcoustic/performance/run_format_benchmark.py，复建基线及命令见同目录README。
固定CPU0、相同Release优化、16次预热、3轮交错；每轮大场景各200样本、小场景4000样本，
两侧使用相同逻辑数据、完整长度/维度/有限值检查和回填目标。最终原始数据与真实命令位于
build/verification/dar1-20261102/performance-production/20261102-012103-summary.json，
完整逐轮表见同目录results.md，双分位门槛结论见gate-decision-v2.json（不覆盖原报告）。

下表为三轮对应分位数的中位数，单位ms；不是合并样本计算的分位数：

| 相同逻辑结果/阶段 | 旧p50/p95 | DAR1 p50/p95 |
|---|---:|---:|
| 2MiB TL 编码 | 0.205428 / 0.287418 | 0.156797 / 0.208848 |
| 2MiB TL 解码及回填 | 0.134189 / 0.177119 | 0.126560 / 0.159162 |
| 2MiB TL 编解码合计 | 0.341711 / 0.453635 | 0.285461 / 0.383337 |
| TL+源场+坐标 编码 | 1.745062 / 2.678894 | 0.307375 / 0.515643 |
| TL+源场+坐标 解码及回填 | 1.415166 / 2.459574 | 0.234727 / 0.388413 |
| TL+源场+坐标 编解码合计 | 2.933052 / 3.602042 | 0.544820 / 0.896852 |
| 合成数组整理：拥有列复制→借用描述 | 1.570848 / 2.082936 | 0.000030 / 0.000031 |

2MiB TL编码p50三轮下降23.60%/24.09%/23.67%，解码下降3.21%/8.01%/5.69%，合计下降14.22%/17.06%/16.46%。
第3轮解码p95为0.229526→0.296475ms（+29.17%），合计p95为0.537161→0.587384ms（+9.35%）；
前两轮未出现同阶段同分位超过5%的退化，因此不触发至少两轮稳定失败门槛，不能宣称尾延迟稳定改善。
门槛同时检查整理/编码/解码/合计的p50与p95，硬性范围为逻辑TL不少于1MiB。
新增正式脚本合同 dcp_scripts_acoustic_format_benchmark_test 验证双分位两轮失败、单轮保留、1MiB边界及空/缺配对拒绝。

小3×5单独记录固定开销：正文132→200字节；编解码合计p50三轮85/91/83ns→177/165/165ns，
增加92/74/82ns，不把它归入大数组门槛，也不称所有场景提速。
大TL正文2,097,164→2,097,232字节（+68）；相同多结果正文4,203,441→4,202,696字节。
独立进程峰值RSS三轮中位数分别14,464→12,312KiB、24,532→20,524KiB。

这是编解码与合成整理微基准：整理探针只代表同量原始数组的通用列复制与固定目录借用，近30ns的新整理值接近计时开销；
不含物理解算、完整Executor停止/时钟检查、HTTP、排队或传输。RSS含链接映像、输入、回填、采样、临时及上一包/新包，
不能外推生产峰值或整链路提速；事件等逐记录性能未单独量化。没有把减少所选结果数量计作编码收益。


## 2026-11-01 数据结构与数据流整改验收

基线为 e48cda36 加用户已有三处声学改动，未提交、未部署。保留原声学双格式路径与用户在工作区推进的改动，
未修改 Global/Scjs、算法原核内部或 brpc recipe/补丁。结果实现、部署脚本与消费者的结论分别核验，不用归档计划替代当前证据。
证据根为 build/verification/implementation-20261101，存储/目录/Call 的细项另见 build/verification/control-20261101。

| 范围与实际入口 | 结果与证据 |
|---|---|
| 正式生产构建：DCP_BUILD_JOBS=2 ./scripts/build.sh debug / release | 两配置退出 0；build-*-official.log、build-*-final-relink.log。最终 HTTP 改动后再次重链正式平台 |
| 完整测试：python3 scripts/ci/run-isolated-tests.py <mode> --suite all -- --parallel 2 --output-on-failure | Debug 首轮 129 项中 101 过/28 失败；失败及新受影响共 32 项复验全过，275.18 秒；Release 首轮 127 过/2 失败，受影响装配/API/维护等 12 项复验全过，130.34 秒。最终 API 三目标在两配置另作最小复验；原失败日志保留 |
| 最新测试源：dcp_platform_job_service_test | 新增热接收失败及冷满 Timeout/Cancel/Close 后泛化回调不能覆盖终态；最后测试前提修改后三配置各 26/26 通过，job-service-three-config-final-manifest.json |
| 定向 ASan/UBSan | 结果/Job/HTTP 六目标 6/6、135 case；后续发送状态改动后 API 三目标 3/3、75 case，最新 Service 26 case 另复验。detect_leaks=1，仅沿用 test/sanitizers/BrpcLeak.supp；asan-*-final-manifest.json 记录实际抑制数和源码摘要 |
| 存储、目录、Call 和投影 | 本范围 Debug 13/13、最终边界/真实进程集成 7/7；ASan/UBSan 五目标 5/5；13 个 JobResult case、FIFO/Close 两例各重复 100 次均过。control-20261101 的最终 build/test 日志及目录冻结性能探针 |
| LLVM 18 严格全仓选择 | verify.select_files(--all) 与 tidy_groups 先核对全部 188 个自有 TU：常规数据库 185，加正式外部消费者数据库 3。按真实编译器分批扫描，首轮两批中的阻断集中于新增 optional 前提；修复后四个变动单元最终同命令复验退出 0。完整选择/命令见 tidy-final-manifest.json、tidy-final-results.json、tidy-final-rechecked-units.log；不把失败批次退出码改写为 0 |
| 目标隔离：python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode> | 最终 Debug/Release 均退出 0；dependencies-*-final.log，包含标准分区、实际头依赖、禁链和动态库闭包 |
| 格式/语法 | 本轮 58 个手写 C++ 文件 LLVM18 格式通过，不重排用户三处原改动；变更 Python 的 AST 与 git diff --check 通过，format-final.log |
| 构建/离线专项 | build_delivery 50、verify 21、offline_bootstrap 21、offline_verify 10、prepare_offline_bundle 11 项均过；受控材料 16 归档、78,240,769 字节静态校验通过。scripts-final/commands.json 与 *.tool-output.txt 为当时工具输出的摘录，不冒充原始完整磁盘日志 |
| 部署恢复 | 完整 CTest 包含 package_install、deployment_control、watchdog、managed_recovery；FileJournal 容量前置、导入三个直接退出中断点、回滚继续恢复及预算全入口由这些回归覆盖；真实升级/复装预算额外由 component_packages 的 Debug/Release 通过确认 |
| 原生运行描述 | ManagedProcess 六例全部通过，含声明名匹配、错名拒绝、未声明名以及真实受管握手；managed-process-description.log |
| 真实自有 C++ 外部消费者 | 从正式 Global HTTP 桥编译得到真实补充数据库；17 个动态端口协议场景通过，最终正式 combined/control_execution 各 13 场景通过，external-consumers/*-final/summary.json。未修改外部桥源码 |

测试隔离实际核验普通 UID 1000、独立网络空间、独占临时根，并移除 DAC 绕过能力；前提缺失不降级。
完整 CTest 的首轮失败主要是旧 CL-only 成功断言；另有冷容量校验诊断次序、Docker sidecar 夹具、维护后仍假定启动预算重置。
后续修复保留精确字段诊断、真实 checksum 接纳和 W01 耗尽锁存；测试以显式业务 restart 开始下一组维护场景，
同时验证普通 start 被拒、重复 start 不清耗尽及升级/复装保留预算。不会以重试不确定计算掩盖尾部未释放。

HTTP 发送回归覆盖冷热逐字节、零正文、HTTP/1.0 关闭定界、四个慢连接不阻塞第五个、冷文件截断无成功终止块、
完整正文已入一个块后的强 Stop，以及另一个准确 pooled 连接在旧冷连接断流前后仍复用相同本地端点。
32 个真实慢 TCP 每份 3 MiB，采样峰值热 4 席/12,582,912 字节、发送窗口 67,108,864 字节、冷正文 100,663,296 字节；
降冷后热归零、32 份文件租约保活，先断连一半再 Stop，其余真实尾部全部归零。
http-sending-32-clients.log 同时记录 /proc/self/smaps_rollup 的 Anonymous/Pss_File 和系统 /proc/meminfo Cached，保持原 kB 口径。
Cached 不是 DCP 专属页缓存；最终匿名映射可因 allocator 驻留高于起点，不能把逻辑计费说成 RSS 硬界。
该负载是发送链路压力，不代表 32 份 256 MiB、所有真实 Model 包或生产科学场景的性能基准。

ASan 有既有 brpc/bthread 的 __asan_handle_no_return 栈切换支持警告，Conan 共享依赖未完整插桩；
“通过”指记录范围内无 AddressSanitizer/LeakSanitizer/UBSan 错误，不宣称所有依赖和纤程均已覆盖。
TSan 单独配置 build/tsan 后，FIFO/Close 两例行为断言通过，但报告 12 项 data race，CTest 退出 8，**不计 TSan 通过**。
最小对照复用同一真实编译/链接、Conan 库和隔离条件：std::mutex 计数程序退出 0，只有锁类型换成 bthread::Mutex 后
对同锁内计数报两项竞争、退出 66；二者最终计数均 20000。当前依赖配置不能可靠表达 bthread 同步，
不能把全部 DCP 报告直接判成误报，也不能据此证明无竞态。未修改依赖、业务锁、系统 ASLR 或新增抑制。
实际配置、构建、报告和对照见 tsan-job-result-*.log、tsan-job-result-result.json 及 tsan-mutex-comparison/。

额外执行 python3 scripts/verify.py output 退出 1，命中基线已有的 ManagedProcess::Finish 两处最后 stderr 诊断和独立
ProcessSignalMain 一处 CLI 诊断；日志可能尚未初始化或已经 Shutdown。没有删除诊断或扩大豁免，CI lint 的这一失配仍见 work-items V01。
远程 GitHub CI、完整 Docker 镜像运行、aarch64、GCC13 全依赖及真实第三方 Model/外部部署消费者不由本轮本机证据覆盖。

## 工具与环境

| 项目 | 现行要求与事实来源 |
|---|---|
| 自有代码 | C++20、GCC/G++ 13+；关闭语言扩展，保留目标级告警及 `-Werror` |
| 外部兼容边界 | `resources/fastaf` 原核与 Model 兼容夹具固定 C++17，不随自有代码标准升级 |
| 构建 | CMake 3.16+、Ninja；目标架构以 `CMAKE_SYSTEM_PROCESSOR` 为准，支持 x86_64/aarch64 |
| 依赖 | Conan 2，工具版本以 `conan/CONAN_VERSION` 为准；库版本以 `conanfile.py` 和 `cmake/DcpDependencies.cmake` 为准 |
| 格式与分析 | LLVM 18；优先 `clang-format-18`、`clang-tidy-18`，可由 `CLANG_FORMAT`、`CLANG_TIDY` 指定同版本程序 |
| 文件规范 | `.editorconfig`：UTF-8、LF；C++ 排版及诊断分别由 `.clang-format`、`.clang-tidy` 定义 |
| 实测环境 | 下述最新完整验收使用 WSL/Linux x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1、LLVM 18.1.8 |

最低版本要求和某次实测版本不是同一类证据。GCC 13 局部烟测不能替代完整依赖及产品构建，
x86_64 通过不能替代 aarch64 实机、真实 Model 包和目标运行库验收。
普通用户权限、跨 UID 身份和真实服务管理分别验证，避免 root 或额外 capabilities 绕过断言。
有端口冲突时使用独立网络空间，不停止已有服务。缺少特权前提、工具、配置或非空测试选择都不计通过。

## 正式入口与范围选择

以下命令从仓库根目录执行，实际选项以脚本 `--help` 为准。

生产输出门禁保留三个业务 Main 的 CLI 输出，并仅在 `ManagedProcess::Finish` 与
`ProcessSignalMain.cpp` 的 `main` 函数体内允许 `std::cerr`：前者可能在日志初始化前或关闭后
发布最后的退出记录失败诊断，后者是部署脚本读取 stderr 的独立工具。两处不豁免 stdout，
同文件其他函数仍须使用项目日志；注释和字符串先剥离，再按完整函数体核对边界。

```bash
# 生产构建；登记测试，默认不编译测试程序
DCP_BUILD_JOBS=2 ./scripts/build.sh debug
DCP_BUILD_JOBS=2 ./scripts/build.sh release

# 先核对选择，再增量构建所选消费者并运行
python3 -B scripts/run_tests.py debug --suite platform --regex task --list
python3 -B scripts/run_tests.py debug --suite platform --regex task -- --parallel 2
python3 -B scripts/run_tests.py release --suite fast_acoustic -- --parallel 1

# 全量与 GTest XML；XML 位于 test_reports/<mode>/
python3 -B scripts/run_tests.py debug --suite all -- --parallel 2
python3 -B scripts/run_tests.py release --suite all --xml -- --parallel 2

# 格式与静态检查：显式文件列表，不修改输入
python3 -B scripts/verify.py format src/infra/net/Endpoint.cpp src/infra/net/Endpoint.h
python3 -B scripts/verify.py tidy --mode debug src/infra/net/Endpoint.cpp

# 日常组合检查；头文件须同时列出受影响编译单元
python3 -B scripts/verify.py quick --mode debug --suite infra --regex endpoint \
  src/infra/net/Endpoint.cpp src/infra/net/Endpoint.h
python3 -B scripts/verify.py quick --suite scripts --regex verify

# 显式全范围检查及依赖门禁
python3 -B scripts/verify.py output
python3 -B scripts/verify.py format --all
# 外部消费者先通过正式 runner 生成真实数据库；不猜编译参数
python3 -B test/FastAcoustic/system/run_external_acoustic_tests.py \
  --global-root /path/to/Global/models/fastAfModel --json-include /path/to/json/include \
  --build-dir build/debug --output /tmp/dcp-external-evidence --protocol-only
python3 -B scripts/verify.py tidy --all --mode debug --compile-db /tmp/dcp-external-evidence
# CI 仅分析已配置部分时必须显式报告未配置源码
python3 -B scripts/verify.py tidy --configured --mode debug
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 -B scripts/verify.py full
git diff --check
```

`build.sh` 的 `debug/release` 使用各自 `build/<mode>/`，`prod` 关闭测试并使用 Release 构建树。
默认恢复受控离线源码环境；`DCP_OFFLINE=1` 禁止 Conan 访问远程，`DCP_BUILD_JOBS` 为正整数。
Conan 输出保存在 `build/<mode>/conan-install.log`，`--verbose` 提供完整细节。
不要并行写同一构建目录，也不要将切换 `prod` 后未重新配置的目录当成完整测试配置。

`run_tests.py` 从实际 CTest 目录和 `module:/layer:/suite:` 标签选择，不维护另一份测试名清单。
模块集合为 `contracts/infra/transport/platform/plugin_framework/model/fast_acoustic/scripts`，
另支持 `all/http-e2e/unit/integration/system`。多个 `--suite` 取并集，再与 `--regex` 取交集；
未知集合及空选择失败。`--list` 只列出，不构建或执行；`--` 后参数原样交给 CTest。
编译并行由 `DCP_BUILD_JOBS` 控制，CTest 的 `--parallel` 控制测试并行，两者独立。

`verify.py quick` 要求 suite 或 regex，执行文件格式、生产构建、选择确认、所选测试及指定单元 tidy。
它不会自动证明头文件全部消费者已覆盖，也不包含完整依赖门禁或 Sanitizer。
`full` 依次执行裸输出、全格式、Debug/Release 构建与全测试、两配置依赖门禁和 Debug 全 tidy；
首个失败即停止，不能把尚未执行的后续步骤写成通过。它不包含真实部署、性能或 Sanitizer。

`format --all` 枚举 Git 跟踪及未被忽略的新手写 C++，排除生成 Proto、构建产物与依赖缓存。
`tidy` 只接受真实编译数据库中的 `.cpp/.cc/.cxx`，头文件通过消费者检查；CMake、Proto 或编译选项变化后先构建。
全选择中的源文件未配置时明确失败，应先配置对应目标或说明编译数据库的范围，不能跳过后宣称全量。
--compile-db 可重复追加实际外部 runner 的数据库，按真实编译器分别执行；--configured 明确列出未配置源码，不等同 --all。
完整测试在 CI 使用 scripts/ci/run-isolated-tests.py debug/release --suite all -- --parallel 2，保持原普通 UID、
独立网络空间与临时根，移除绕过 DAC 的能力；前提缺失明确失败，不降级 root 或取消隔离。
官方构建、测试、tidy、打包与外部 runner 在完整缓存使用期持共享租约；RESET/准备持缓存外排他锁，不能与读取者竞争移走目录。
依赖门禁需要已编译的核心消费者和真实链接产物，单独补编不等于运行了对应测试。

## 按改动选择验证

| 改动 | 最小充分验证 | 扩大条件 |
|---|---|---|
| 文档、注释 | 内容、相对链接及 `git diff --check`；C++ 注释另查格式 | 改动命令时核对真实入口 |
| C++ 实现 | 改动文件格式、受影响 TU tidy、构建与相关测试 | 行为变化补必要边界、失败及回归 |
| 头文件、公共接口、inline/模板 | 实现与消费者编译、相关测试 | 跨模块增加实际消费者及集成，不能只编声明 |
| RPC、路由、状态、容量 | 单元、协议正负例和相关集成 | 影响执行链时覆盖三种 Platform 拓扑及 HTTP 消费者 |
| 生命周期、借用、回调、并发 | 取消、异常、重入、停止/重启、真实退出及定向 Sanitizer | 公共尾部变化扩大到实际进程与下载/发送消费者 |
| CMake、依赖、Proto | 当前生成、构建、相关消费者及两配置依赖门禁 | 合并、发布或明确要求时 Debug/Release 全量 |
| 脚本、格式/tidy 规则 | 所属合同测试、失败路径、选择范围及真实工具配置 | 核对 CI 使用相同工具与入口 |
| 声学原核、codec、结果 | 当前原核参考、数值/字节对照、损坏包与三拓扑 HTTP | 科学公式变化补符号、单位、来源与受影响模式 |
| 打包、安装、监督恢复 | 组件包安装消费、保留数据、停止/恢复、身份核验及回滚 | systemd、目标发行版、架构与真实跨机分别验收 |

测试注册规则见 [test/README.md](../test/README.md)，可理解性审查见 [readability.md](readability.md)。
已通过且后续修改不影响结论的检查不重复执行；公共合同、同步与生命周期变化不能只靠局部单测收口。

## 核心行为的验收边界

### HTTP 接收与生命周期

- 北向 HTTP v4 使用独立 brpc HTTP Server 和原始 URL 分派。已知长度在头阶段校验/预留，chunked 按实际增长申请。
  框架消息上限和 HTTP 应用正文上限分别验证；超过 4 MiB 的内部正文必须走有界 Stream 分块。
- 验证截断、慢上传、最后一块与期限竞争、接收中超限及 Stop/Join；完整成功前不能进入业务或提交部分正文。
  接收绝对期限、完整接纳后的业务期限分别检查，不能以延长时限掩盖竞争。
- 同步/异步读取和安装失败均验证唯一完成权；Controller、response、Channel、许可及下载租约保持到真实尾部。
  逻辑正文预算不能解释为 RSS 硬上限，也不能从 move 交付直接推导零拷贝。

### 执行、资源与进程恢复

- combined、control/execution、多节点分别覆盖正式组件；根/子调用、实例换代、恢复、取消和停止使用真实绑定。
- 通知完成、逻辑终态与真实退出分别验证；非协作计算返回前不得卸载动态库、释放借用状态或提前归还真实容量。
  回调在锁外执行，覆盖立即完成、异常、重复通知、重入与捕获析构尾部。
- Start/Stop 幂等、失败回滚、启动中取消、固定期限排空和重启换代分别测试，不能在回调内等待自身停止。
- 监督恢复核对 PID、启动 tick、进程 UUID、运行记录及冻结配置。未确认身份不得冒充停止，
  pidfd 不可用时不能退化为未核验的裸 PID 强杀；退出码未知保持未知。
- 临时存储验证额度/水位、写入失败回滚、发布原子性和读取租约；同步结果不持久恢复，
  旧结果目录及 results.sqlite3 按保护规则跳过清理。单 Store 额度不能宣称覆盖同文件系统全部 Store 的统一磁盘硬边界。

### 科学与二进制结果

现行范围是Bellhop受控原核、FastAcoustic接入、CBOR结果和独立消费者；模式、单位与可用性见
[prepared-field-protocol.md](prepared-field-protocol.md)。原核边界见 [resources/fastaf/README.md](../resources/fastaf/README.md)。

- 同编译条件下以原核直调/串行参考检查有效数据；接入变化保留适用的逐字节对照；协议迁移比较相同科学值、形状、状态与分组，不能要求不同格式字节相等。
  串行参考精确检查，并行浮点累加沿用当前消费者的 1e-3 dB 判据；不能重录参考或放宽容差收口。
  同实现散列只证明结果一致，不能代替独立科学正确性证据。
- CBOR正文自带profile、实际shape和状态；校验标准typed标签/长度、列块同长、分组终点、有限TL、截断和尾随字节，不依赖请求网格。
  命名记录列按消费者实际使用核对名称和精度；基础结构通过不等于已校验所有未消费科学列的语义。
  损坏结果整体拒绝，不截断记录冒充成功；JSON仅用于请求和平台错误，不作为声学成功结果。
  独立 Python/C++ 消费者与 HTTP 三拓扑共同覆盖实际公开合同。
- 原核未计算或未留存的数据明确不可用；HFM 事件不是最终 RL，Arrivals 原容量是否舍弃记录仍不可知。
  DCP 测试不等于 Global/Scjs 环境准备、观测修正、多方位及最终文件业务已验收。
- 性能比较冻结源码、工具链、输入、产物、轮次与背景负载，分别报告完整调用、阶段观测和内存峰值。
  保留负向观察与波动，局部微基准或旧 SDK 链路结果不能外推当前端到端提速。

## Sanitizer 与隔离执行

ASan/UBSan 与 TSan 使用独立构建树，选择与风险对应的当前消费者；先重新配置并核对目标存在，
不能运行旧二进制充当新源码证据。配置示例见 [test/sanitizers/README.md](../test/sanitizers/README.md)。

ASan/UBSan 保持 `detect_leaks=1`、`halt_on_error=1`，适用时开启 `strict_string_checks=1`；
LSan 仅沿用 `test/sanitizers/BrpcLeak.supp` 对 `brpc::Server::StartInternal` 的窄抑制，
保留 `print_suppressions=1` 并记录实际匹配数量，不为 DCP 对象增加宽泛抑制。
Conan 共享依赖未完整插桩，bthread 栈切换也有限制，DCP 专项通过不等于全依赖或整条 RPC 覆盖。
TSan 本地 std 同步与未插桩 brpc/bthread 的结果分开报告；出现诊断、不支持 fork 或未执行都不计通过。

全量权限测试的一个已用隔离方式如下，仅在主机允许用户/网络命名空间且工具齐备时适用：

```bash
unshare --map-current-user --net --keep-caps bash -lc '
  ip link set lo up &&
  setpriv --ambient-caps=-all --inh-caps=-all \
    --bounding-set=-dac_override,-dac_read_search env DCP_BUILD_JOBS=2 \
    python3 -B scripts/run_tests.py debug --suite all -- --parallel 2 --output-on-failure'
```

该方式保留当前 UID；映射为 root 会改变权限测试含义。root-only 跨 UID 专项另需真实权限环境，
不能以普通用户全量中的跳过代替。独立网络空间不等于 systemd/PID 1、真实断电或多机实网已验证。

## 诊断与证据记录

1. 记录源码提交及工作区差异/摘要、工具版本、构建模式、实际命令与退出码，说明测试和二进制的对应关系。
2. 记录非空选择、CTest 目标数与 GTest case 数；分别保留首次失败和修复后复验，不把分批收口写成一次全绿。
3. 指明未覆盖环境、未插桩依赖、跳过及临时验证配置；底层 CMake/CTest 专项须注明范围。
4. 现行摘要只更新受影响结论；日志、源码清单与原始样本使用独立 `build/verification/<专题>/`，不覆盖旧证据。
   `build/` 通常被 Git 忽略，本机路径不等于仓库已携带这些产物。
5. 当前问题只在 [work-items.md](work-items.md) 维护；详细过程从 Git 历史追溯，不另建按日期重复的计划/完成台账。

编译错误与 `.clang-tidy` 错误级诊断必须处理；命名、性能和复杂度提示仍需审查，退出 0 不等于零告警。
确认误报只在最窄位置使用带检查名和中文理由的例外，不通过机械拆分、降低阈值或目录级关闭规则消除提示。

## 本轮逐模块精简验收（2026-10-31）

本次代码整改独立于文档合并及下文历史验收。以 `ea3b19311389b03e11768a215f0e034fb2d220cd`
加本轮48个手写C++文件为范围（40生产、8测试），生产净减少195行；逐模块问题、保留依据、
命令、源码摘要及原始日志见 `build/verification/reuse-20261031/` 的
`module-review.md`、`commands.txt`、`final-results.json`，不恢复历史长篇整改文档。

主要整改为18个既有完整值默认比较、容器擦除/存在/前后缀及成员投影；Console复用既有FD RAII，
Job复用MatchesJob，节点报告移动接管，Runtime结果规范化收敛到Finish，声学直接复用Encode校验，
Stream复用完整解码报告和快照回调。保持原异常规格、NodeSnapshot深比较、实例代次、子执行事实、
ACK/真实退出、固定小端和Model路径组件边界；不新增依赖、抽象层、状态或线上字段。

| 实际验证 | 结果与证据 |
|---|---|
| 正式Debug/Release全量入口 | 各127/127，460.20/371.49秒；`tests-debug.log`、`tests-release.log`。Debug已配置树重编224步，Release正式build.sh成功，全部消费者另重编143步；含真实安装、两ABI及HTTP各拓扑 |
| 最后测试变更定向复验 | Console故障用例加强后Debug重编1/1；Model测试optional显式失败返回后Debug/Release/ASan均重编1/1；`console-final-debug.log`、`model-package-final-*.log`。生产源没有后续变化，不把定向复验冒充新一轮全量 |
| 改动单元完整规则静态分析 | 首轮39单元仅新增ModelPackageTest一处optional访问阻断；修正后该文件完整规则退出0，其余38单元未变且无阻断。保留`tidy-debug.log`失败与`tidy-model-package-final.log`复验；规则及豁免不变，不宣称全仓tidy |
| 格式与两配置依赖门禁 | 48文件LLVM18格式及差异空白通过；Debug/Release标准分区、JSON功能面、禁链、实际头依赖、独立链接和动态库均通过；`format-final.log`、`dependencies-{debug,release}.log` |
| 定向ASan/UBSan | 已配置独立树重编7目标，7/7、189用例、10.80秒；Stream/Relay、Runtime、NodeService、Model包、Console和BAC1；`build-asan.log`、`asan-tests.log` |

Sanitizer保持leak/strict_string_checks/halt_on_error；唯一既有brpc抑制匹配27次/2376字节，
有2次非致命`__asan_handle_no_return`栈切换警告，无后续检测器错误。Conan共享依赖未插桩。
本轮未做TSan、ARM实机、最低GCC13完整构建、完整Docker产品镜像或Global/Scjs正式工程验收；
没有性能测量，不将减少复制/校验次数外推为端到端提速。未部署或发布，原临时目录与并行文档整理保留。

## 可追溯的历史验收摘要

以下为原文迁移摘要，未在本次文档整理中重跑。测试数、源码与环境保持各专题自身范围；
本机证据若不可用，只能从 Git 找回当时记录，不能补造日志或推导当前组合已通过。

### v3.0.0 三项隔离修复合入验收（2026-11-05）

基线为 v3.0.0 的 `ea3b1931`，本轮验证代码为 `6951fd49`，仅包含以下三个原提交：

- `c740dac3`：退出报告端口旧捕获在锁外释放；线程创建失败恢复原端口。
- `fdd59a8a`：复制外部异常文本前限制扫描为 4096 字节；两种 ABI 超限路径补齐原始返回码日志。
- `6951fd49`：错误 JSON 输出边界替换非法或截断 UTF-8，保留既定 HTTP 状态、公开错误码及合法文本。

`codex/quality-evidence-20261031` 是独立开发线，本轮没有引入其提交。
RPC 保持 16，Model C++17 外部 ABI、成功正文及现有生命周期合同不变；原提交自带回归、夹具、链接依赖与模块说明完整保留。
验证使用独立 worktree 和复制的 Conan 缓存，未修改原工作区文件或共享依赖缓存。

#### 实际命令与结果

证据位于原工作区 `build/verification/v3-isolated-fixes-20261105/`。
`validation-results.json`、`static-summary.json`、`component-short-results.json` 保存完整命令、退出码与耗时。
工具为 WSL/Linux x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1、LLVM 18。

| 检查 | 实际结果 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 ./scripts/build.sh debug` | 退出 0；独立 CONAN_HOME；530.08 秒 |
| 同入口 release | 退出 0；184.59 秒 |
| `python3 -B scripts/run_tests.py debug --suite all -- --parallel 2 --output-on-failure` | 实际执行 127 项，126 通过、1 项路径环境失败；退出 8，含消费者构建共 549.59 秒，CTest 307.45 秒 |
| 同入口 release | 实际执行 127 项，126 通过、同一项路径环境失败；退出 8，含消费者构建共 495.30 秒，CTest 244.77 秒 |
| 三个直接回归目标 | 两配置的 dcp_plugin_execution_runtime_test、dcp_model_plugin_test、dcp_platform_api_server_test 均通过 |
| 两配置 `scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 退出均为 0；Debug 42.34 秒、Release 51.51 秒 |
| `scripts/verify.py format <7个改动CPP>` | LLVM 18，7/7 通过，退出 0 |
| `scripts/verify.py tidy --mode debug <7个改动CPP>` | 7/7 实际分析，退出 0；有提示级诊断，未降低规则或机械拆分测试 |
| `git diff --check ea3b1931..HEAD` | 退出 0 |

全量测试在 `unshare --map-current-user --net --keep-caps` 内运行，启用 loopback，
使用 setpriv 清除 ambient/inheritable 及 DAC override/read-search 能力，保持 UID 1000；两配置串行执行。
CONAN_HOME 指向证据目录内的独立副本，复用受控依赖产物，不把本轮结果表述为依赖空缓存重编。

#### 首轮失败与完整组件补验

两配置首轮唯一失败均为 dcp_scripts_component_packages_test：较长的隔离 worktree 路径使实际安装根的 Unix socket 地址超限，
报 `AF_UNIX path too long`。原失败日志和退出码完整保留，没有写成一次全绿。

补验仅在私有 user/net/mount 命名空间把原构建目录 bind 到短路径；stat 验证同一 inode、UID 1000，
清除 DAC 能力后原样执行 `python3 -B test/scripts/test_component_packages.py --build-dir <短路径>/<mode>`。
每轮重新打包，未使用 --reuse-packages，没有修改源码、断言或步骤期限。

| 配置 | 补验结果 | 原正式总期限 |
|---|---|---|
| debug | 退出 0，165.913 秒 | 360 秒，实际未超限 |
| release | 退出 0，114.925 秒 | 360 秒，实际未超限 |


组件补验完整覆盖安装、默认声学、Model 同库摘要及两种 ABI 长 UTF-8 调用、登记/停止重启、三拓扑、角色恢复、升级及卸载。
因此各配置的 127 项覆盖均已闭环，但首轮 CTest 仍记录为 126/127 加组件独立补验通过。
短路径命名空间退出后，仅移除本轮创建的空挂载点；原长路径失败现场保留。

#### 旧基线检查缺口与未覆盖范围

- 全仓输出门禁退出 2：ManagedProcess.cpp:338/340 和 ProcessSignalMain.cpp:96 的三处裸输出。
- 全仓格式退出 1：未修改的 ModelPlugin.cpp:89/96。涉及文件、verify.py 与 .clang-format 在候选和 ea3b1931
  的 Git blob 相同，另以旧基线正文独立复现相同格式失败；不把这些门禁写成通过。
- tidy --all 退出 2：三个外部消费者单元未进入当前主编译数据库：
  examples/FastAcoustic/DcpFastAcoustic.cpp、test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp、
  test/FastAcoustic/integration/DcpFastAcousticExternalTest.cpp。未放宽选择范围或检查规则，不能宣称全仓 tidy 通过。
- 新增死亡测试和双 ABI 日志测试各有一处认知复杂度提示，包含 GTest 宏展开；源码复审未发现因此产生的正确性问题。
- 本轮没有额外执行 Sanitizer、aarch64、最低 GCC 13 完整构建、真实 root 跨 UID 专项或远程 CI；未部署、发布或推送。
  模型诊断临时分配的有界性由 strnlen(..., 4096) 后定长构造及源码复审确认；回归验证最终诊断字节边界，
  不将其表述为分配次数测试。线程创建失败回滚没有专项故障注入。

以下历史记录保持原样，其结论仅适用于当时源码及环境。

### C++20 与外部 C++17 兼容（2026-10-31）

证据根：`build/verification/cpp20-upgrade/`。

| 范围 | 当时实际结果与主要证据 |
|---|---|
| 正式构建与全测试 | Debug/Release 构建退出 0；全量各 127/127 CTest，421.58/394.64 秒；`build-*-final.log`、`tests-debug-final.log`、`tests-release-complete.log` 及 details |
| 兼容与科学 | Model 两 ABI、64 KiB UTF-8、真实安装/登记/重启/换代通过；13 种模式 BAC 在 C++20 接入与 C++17 原核下逐字节一致；`scientific-comparison.json` |
| 依赖和离线 | 两配置标准分区、JSON 宏、头闭包、禁链/独立链接通过；空缓存禁远程图闭包、三包两配置实际 C++20 产物及不匹配 install 负例；`target-dependencies-final-results.json`、`dependency-artifacts-*.json` |
| Sanitizer | 4 目标、75 case，通过；既有 LSan 抑制匹配 3 次/264 字节；`asan-result.json`、`asan-tests.log` |
| 最低工具链与权限 | 断网 Ubuntu 24.04/GCC 13.3 局部烟测；真实 root 容器跨 UID 专项 1/1；`docker-gcc13-smoke.json`、`watchdog-root-container.json/log` |

首轮 root 映射导致权限断言失效，改为保留 UID 并移除相关 capabilities 后复验，root 专项由真实容器补齐。
Debug 声学自然退出观察首轮失败，经直接对照后仅调整测试工作量并声明 `PROCESSORS=9`，
3 秒业务期限、20 秒观察、120 秒 CTest 及断言保持；原失败见 `debug-acoustic-*.json/log`。
最低工具链烟测不是 GCC 13 完整产品构建；空缓存图闭包不等于全部依赖从零编译。

### 存量静态阻断收口（2026-10-31）

证据根：`build/verification/cpp20-static-fixes/`。

| 范围 | 当时实际结果与主要证据 |
|---|---|
| 静态闭环 | 225 条原始 error 去重为 201 处，涉及 28 文件；199 处 optional、1 处枚举负例、1 处异常隔离。28 TU 正式 tidy 复验退出 0，另 154 未变单元沿用升级证据；`tidy-closure.json` |
| 两配置与全量 | 受影响消费者两配置各 67 项增量构建退出 0；Debug/Release 全量各 127/127，417.75/341.30 秒；`build-*.log`、`tests-*.log`、details |
| Sanitizer与格式 | 5 目标、85 case，通过；既有 LSan 抑制匹配 10 次/880 字节，记录一次 `__asan_handle_no_return` 栈识别警告；33 文件 LLVM18 格式通过；`asan-result.json`、`format-and-exception-final.json` |

汇总为 `final-results.json`。optional 未加抑制；故意未知枚举只保留单行具名检查负例例外。
201 个静态诊断位置不等于 201 个已证明的运行缺陷。升级阶段三组 tidy 退出 1 的日志仍为失败，
该闭环不将它们改报通过，也未解决 `tidy --all` 的未配置源前置问题。

### 看门狗恢复、冻结配置与在线状态（2026-10-29）

证据根：`build/verification/status-1029/`。

| 范围 | 当时实际结果与主要证据 |
|---|---|
| 原生/部署与生命周期 | 消费者 21/21；最终生命周期/状态 5/5，32.83 秒，含最终 25 场景恢复矩阵；`final-consumers-passed.log`、`final-lifecycle.log` |
| 身份及退出 | 运行记录损坏、部分缺失、未确认 PID 阻断、整代派生进程、错 tick；注入 `pidfd_open ENOSYS` 后拒绝裸 PID 强杀，退出码未知仍为 null |
| 完整包安装 | package_install/component_packages 2/2，204.21 秒；`final-package-consumer.log` |
| 真实 systemd | 独占 Ubuntu 26.04/PID 1 systemd/无网络容器：SIGKILL 接管保留身份、scope 存活、预算耗尽计算仍可用、完整 restart/stop、manual 迁移及升级/卸载通过；`systemd-final/report.json`、`journal.log`、`container.json` |
| 查询测量 | 28 个真实 Model，15 次 CLI+IPC+投影查询，中位 0.129717 秒、P95 0.168190 秒，daemon 描述调用计数 0；`online-benchmark-measured.json` |

该阶段未跑全仓、Sanitizer、aarch64、旧内核或 Python 3.7.9 实机；ENOSYS 是注入证据。
真实隔离 systemd 验收已经完成，不能沿用更早“未验收 systemd”的状态，也不代表用户环境已部署。
手动 `watchdog start` 在无存活业务进程时重置预算的 P2 仍为独立未闭环项，自动恢复通过不能代替该入口。

### 声学完整结果（2026-10-26）

证据根：`build/verification/acoustic-outputs/`。Release 最终 9/9，三拓扑各覆盖 13 类模式、宽带、
45,300,629 字节完整结果、独立 Python/C++ 解码与串行原核对照；321 种损坏包拒绝、跨语言摘要一致。
依赖门禁正反例 44/44 及真实头/链接/动态库通过；ASan/UBSan 完整结果 1 目标/9 case 通过，无新增抑制。
主要证据为 `tests-boundary.log`、`dependencies-final.log`、`asan-test-final.log`。
普通事件短格式曾暴露未初始化介质字段，提取层以 `boundaryMediumValid` 和不可用 NaN 修复交付，
不修改原核 trace 算法；早期失败保留。未覆盖全仓、TSan、ARM、多机实网或正式 Scjs 最终业务。

### 执行与运维链路（2026-10-24）

证据根：`build/verification/execution-ops-optimization/`。Release 七集合 115/115、377.60 秒，
ASan/UBSan 5/5、TSan 本地 runtime/child_calls 2/2 及无 RPC 停止恢复专项 1/1；
见 `acceptance-final.log`、`asan-acceptance-tests.log`、`tsan-acceptance-tests.log`、`tsan-unified-fault.log`。
启动取消早于进程入组的竞态经确定性回归修复，未靠扩大时限收口。
完整 unified_execution 早期 brpc/bthread TSan 诊断及投影 fork 限制不计通过；本地专项不能外推 RPC 全链。

### HTTP 渐进接收（2026-10-14）

证据根：`build/verification/http-progressive-v118/`。当时 Debug/Release Platform 相关各 8/8、
HTTP 四消费者各 4/4，ASan/UBSan 四目标通过；最后一块/截止竞争补充后三配置 API server 各 28 case 通过。
日志为 `debug-platform-final.log`、`release-platform-tests.log`、`asan-tests-final.log`、
`deadline-race-{debug,release,asan}-tests.log`；两配置依赖门禁通过。
首轮截断上传及客户端等 EOF 的失败经修正复验，未抹除；当次既有 brpc LSan 抑制匹配数为
service 19、server 6、application 85、combined lifecycle 12。
旧探针 16/64 MiB 数据是当时性能专项，超过现行 4 MiB 应用上限，不能作为当前允许接收的依据，
也不证明 RSS 硬上限、零拷贝或相对旧实现提速。当前服务注册及边界以现行架构/API README 为准。

### 原核源码迁移与状态返回（2026-10-16）

`build/verification/fastaf-consolidation/`：两模式构建通过，Debug 首轮 23/24，端口及隔离凭据问题排除后
组件包 1/1 复验，原选择分批收口；Release 声学 7/7，33 个门禁正反例及实际头/链接/动态库检查通过，
ASan/UBSan 3/3。迁移前后 BTL1 逐字节相同、50 个内部文件与 Global 五关键文件摘要保持；
证据为 `debug-package-final.log`、`release-tests.log`、`source-report.json` 和 `asan-tests.log`。

`build/verification/fastaf-error-results/`：两模式声学各 7/7、核心最终 1/1、ASan/UBSan 3/3；
外部适配协议 9 项、combined/control_execution 各 13 场景，152 字节串行 BTL1 与基线相同；
见 `debug-final.log`、`release-final.log`、`asan-final-tests.log`、`external-tests.log`、`summary.json`。
两轮均未覆盖全仓、TSan、ARM、多机实网或正式 Global/Scjs 业务；当时取消/物理校验/旧入口已演进，
这些通过结果只解释历史修改，不是当前原核控制或接口说明。

## 当前验收缺口的处理

截至上述最新历史记录，`tidy --all` 仍被三个未配置客户端源阻断，CI 仍调用已删除的 `run_cgroup_tests.py`；
完整 Docker 产品镜像曾因工具下载超时未完成，aarch64 真包/真实 Model 与多机实网仍缺验收。
它们及手动监督预算问题统一在 [work-items.md](work-items.md) 跟踪，不能用文档整理或局部通过关闭。
早期已退役内存预算、旧 SDK 峰值归因及旧协议迁移只作历史结论，不自动恢复为现行任务；
后续验收先核对当前设计与源码，不能直接复制过期测试名、时限或待办。

## 2026-11-05：FastAcoustic 协议无关精简

本次保留现有 acoustic_raw_v1、11 类结果及原文件 API，删除未进入正式插件路径的 FastAcousticLocal、
FastAcousticStatus 和 TL 结果包装；共用 TL 后处理直接返回数组。Gaussian 删除状态码/错误文本/异常的中转，
保留原异常类型、RAII、小网格镜像和既有数值顺序，未增加字段校验。

ThreadPool 删除 TaskGroup、重复提交转发和无调用者的 wait_completion。
每次请求只等待自己提交得到的全部 future；成功或异常均先释放 callable 捕获，再发布 future 结果。
runRay/runField 在部分提交失败、单任务异常时继续收集其余已接收项，最后传播异常；
整池 Close/Drain/join 及构造失败回滚仍保留。线程池回归同时覆盖成功和异常时的捕获析构屏障、
独立请求互不等待、关闭后拒绝、超时后保活、恢复复用和关闭排空。

实际执行：

- `DCP_BUILD_JOBS=2 ./scripts/build.sh release`：通过。
- `DCP_BUILD_JOBS=2 python3 -B scripts/ci/run-isolated-tests.py release --suite fast_acoustic -- --output-on-failure -j 1`：
  普通 UID=1000、隔离网络下 12/12 通过，包含三种真实 HTTP 拓扑、插件生命周期、全部结果和独立消费者。
- 新增 Gaussian 公共异常合同回归后，重新编译并以 CTest 定向执行 core：1/1 通过。
- 按 test/sanitizers/README.md 方式，在 `build/verification/acoustic-cleanup-20261105/asan` 配置独立 Debug ASan/UBSan，
  构建并执行 core/thread_pool/allocation/full_result：4/4 通过；启用 detect_leaks=1、halt_on_error=1，无泄漏抑制。
- `python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release`：通过。
- 现行 EncodingBenchmark 使用 Release 正式参数重新编译，TL/Event/多结果各 20 次编码及独立解码烟测通过；
  这些样本只验证调用者迁移，不作为性能提升或 CBOR 性能门槛的证据。
- `git diff --check` 及本次修改行/文件的 clang-format-18 检查通过。

日志、构建命令和源码摘要位于 `build/verification/acoustic-cleanup-20261105/`。
历史 BaselineFormatBench 继续使用封存源码头及旧库，未迁移成生产接口。
本次未执行全仓测试、插件宿主的 Sanitizer、TSan 或客户端 npm 验证；未改变客户端和公共线上协议。

## 2026-11-05：节点内最低32条声线分工

按用户确定的边界，节点之间只分发完整声学请求/断面，不实现声线层跨节点分片或部分声场归并。
本次只改变节点内 Ray 与 C/I/S 场计算的分工策略，保留原物理输入、11类结果、acoustic_raw_v1 和既有文件 API。
没有增加字段、范围、有限性或总声线数校验，也没有新增可配置参数。

- 在原核现有 totalTasks 建立后，以 GetWorkerCount 统一计算 min(线程配额, max(1, totalTasks/32))。
  向下整除后跨步均分；总数不足32条仍由一项完成，不拒绝请求、不截掉声线。
- Ray 临时区按实际工作项数分配 MaxN 槽；runRay/runField 的提交数与跨步步长使用同一个规则。
  getNumThreads 保留调用者配额，actualThreads/actual_threads 记录本机工作项数，不表示CPU瞬时并发数。
- 线程池初始化后的大小固定，粒度只控制每请求提交数与临时区，不创建、销毁或缩放池线程。
- 不另存工作项计数，不修改逐请求 future 收集、异常传播、捕获释放或整池关闭排空机制。
- Ray 最终结果缓存仍按原容量分配；按实际轨迹分配缓存、Gaussian 遍历调整、CBOR/MessagePack 均未并入。

典型分工：81条/8线程为2项，361条/8线程仍为8项，361条/16线程为11项。
新增回归覆盖31/32/33、63/64/65、95/96/97、255/256/257边界，三种TL模式与串行值比较沿用1e-3 dB容差；
Ray 模式逐声线比较坐标、幅度、时延、发射角和点数，并在同一原核对象和线程池上重复运行。
HTTP 以81条验证2项，以361条验证9项及旧 NumThreads 字段兼容忽略。

实际执行：

- `DCP_BUILD_JOBS=2 python3 -B scripts/run_tests.py release --suite fast_acoustic -- --output-on-failure -j 1`：
  最终单次12/12通过，110.93秒，包含三种真实HTTP拓扑；日志为 release-final.log。
  首轮发现HTTP两处旧断言仍将9线程配额当工作项，不能计为通过；保留首轮日志，并同步断言后复验。
- 按 test/sanitizers/README.md 的插桩方式，独立配置 build/verification/min-rays-32/asan，
  复用Release Conan依赖，以 -O1 -g -DNDEBUG 及 address,undefined、fno-omit-frame-pointer 插桩原核和消费者。
  core/allocation/thread_pool/full_result 最终4/4通过，6.23秒；detect_leaks=1、halt_on_error=1，未新增抑制。
  日志为 asan-configure.log、asan-build-final.log、asan-tests-final.log，完整配置参数见 asan-command.txt。
- 5个C++修改文件的变更行经clang-format-18核对；git diff --check通过。
- 开始时已有的docs/work-items.md修改逐字节保留；docs/verification.md原内容保留，仅追加本节。

本轮未跑全仓测试、TSan、aarch64或客户端npm；未新增跨节点性能、多请求吞吐或声线数/积分步长科学收敛验证。
32条是本轮确认的固定分工策略，不将此前单机单请求的性能实验表述为集群吞吐最优证据。
未部署。证据与源码摘要位于 build/verification/min-rays-32/。

## 2026-11-05：CBOR输出迁移阶段一执行

基线b89bf3d9，原核包含7ec32e24的最低32条分工。只新增隔离性能/科学对照工具，
未修改生产编码、原核/插件、正式依赖、版本、RPC、投影或独立客户端，未提交或部署。
完整方法与复跑入口见[test/FastAcoustic/performance/cbor/README.md](../test/FastAcoustic/performance/cbor/README.md)。

用户更新了时间门槛：对编码和完整编解码分别判断，raw p95不足1ms时允许增加最多1ms，
否则仍最多回退20%。内存门槛保持原定大结果≤1.1倍、小结果增量≤2MiB。

固定单CPU、Release、五轮交错、每轮20次预热及200次采样；以下只采用修正后的标准标签和正确规模结果：

| Event记录数 | 编码p95 raw→CBOR | 完整编解码p95 raw→CBOR | 更新门槛 |
|---|---|---|---|
| 4096 | 0.148→0.818ms | 0.787→0.950ms | 通过 |
| 131072 | 16.164→23.313ms | 32.396→41.021ms | 编码+44.2%、完整+26.6%，未通过 |

两组编码及独立解码VmHWM通过。131072条约35MB，未满足保留的20%门槛，因此按计划停在原型阶段，
没有启动公共协议/消费者迁移或旧codec删除；不将源码已完成的隔离原型视为生产交付。

Event六组字段/分组/特殊值、额度、取消恢复、损坏正文对照通过；最终原型ASan/UBSan六组通过，
仅新增原型代码插桩，复用core/TinyCBOR库未重插桩，不等同全量原核Sanitizer验收。
Python cbor2==5.6.5和Node cbor-x==1.6.9各六份Event夹具逐字段通过，错误标签及尾随项负例明确失败。
Python3.14使用纯Python cbor2，Event无float32列，因此不宣称float32跨语言科学值已验证。
补充TL/多结果/Ray/Arrival共16组科学/失败恢复和7个工具错误路径通过，32条单次功能烟测不计为性能验收。

跨语言核对发现初版浮点标签错误，已按RFC8746更正float32/float64小端标签为85/86，全部有效证据重跑；
另修复科学夹具循环遮蔽测量规模，并核对每个子进程的记录数与冻结配置一致。
错误标签/误选规模材料保存在invalid-float-tags和invalid-record-selection，不参与当前结论。

证据位于build/verification/cbor-phase1-20261105/：gate-summary.json、event-131072/gate-summary.json、
run-standard日志、原始r*-*.json、science-final.json、asan-results-standard.json、cross-language/和other/。
准备脚本仅格式整理后重编，原型二进制与正式测量时SHA256一致。新增工具3项合同测试、Cpp格式与Python语法检查通过。
未运行其他场景正式性能、CBOR三拓扑、全仓回归、客户端npm、离线分发刷新或目标架构验收。


## 2026-11-05：CBOR生产迁移验收

最新状态：2026-11-06用户已批准大Event full增量+60ms例外，冻结样本重判为9项原门槛通过、1项例外接受。
下文各阶段20ms/9/10结论按当时规则保留，最新验收见本节末“性能例外批准与冻结证据重判”。

用户后续接受大结果的绝对耗时增加，授权继续迁移；本节覆盖上一节“停在阶段一”的当时结论。
大结果为旧正文≥1MiB或Event/RayPoint/Arrival等记录≥4096，编码和完整编解码p95各允许raw+20ms；
小结果旧p95<1ms允许+1ms，否则仍≤raw×1.2。连续数组按正文大小判断，不按标量数当记录。
131072在Event场景中是记录条数，旧正文35,389,960B（约33.8MiB），不是声线数。
RSS仍为大结果≤旧1.1倍、小结果≤旧+2MiB，正文大小单列报告。

生产仅CBOR成功输出，JSON请求/错误保持；DCP及内置插件2.0.0、RPC18、声学schema2、投影15，静态身份Schema12不变。
core/output/reader分别隔离；旧固定布局Format/Request/Writer/codec及旧BTL/BAC→raw性能驱动实际删除。
原核src本轮无新增改动，插件无新增物理参数校验；11类科学映射仍由独立output维护。

主要证据目录：build/verification/cbor-production/、cbor-phase1-20261105/production/，
跨仓客户端及外部C++实际消费者见cbor-phase1-20261105/client/Report.md。

已完成：

- 正式DCP_BUILD_JOBS=2 ./scripts/build.sh release成功；声学正式隔离套件12/12通过，含三种真实HTTP拓扑、全部科学结果、额度/取消恢复。
- 公共编码/RPC/HTTP/投影/快照7个CTest目标通过。Postman108场景及406脚本、Python45场HTTP与7科学夹具全截断、C++18桥边界通过。
- 外部C++五参数入口经combined和control/execution各14场真实科学/错误/并发恢复通过；Windows真实客户端CBOR预览、.cbor原字节下载、请求归档和JSON错误展示通过。
- 独立client npm ci、npm run verify通过：167项、159通过、8项原有跳过；跨仓投影合同8项通过，已有dirty基线和声学增量摘要保留。
- ASan/UBSan独立树6/6通过（原核、分配、线程池、插件、11类科学、reader）。本轮core/output/reader及所需自有闭包插桩，Conan共享库与TinyCBOR未重新插桩；沿用既有BrpcLeak.supp，无新增抑制。
- 官方离线静态与空缓存Debug/Release闭包各17节点通过；新空home仅从受控recipe/source恢复，无binary，TinyCBOR实际源码构建shared=False/fPIC=True并完成公开API往返。未证明全DCP所有依赖从空缓存完整编译。
- 最终44个改动手写C++文件LLVM18格式只读检查、34个Python文件AST与git diff --check通过。实际生产目标依赖门禁已通过（dependencies-final.log）；容量余量修正后fast_acoustic12项、ASan/UBSan6项再次通过（*.final.log）。

全仓正式隔离选择132项，首次126项通过、6项失败：test_standalone_e2e.py遗漏PRAGMA14→15导致组件包及四种e2e失败；
测试目录合同仍断言Model CLI只需两个目标，与已有包含acoustic的真实CLI依赖不一致。两处测试断言已修正，
受影响5项e2e/组件包和1项目录合同全部定向复验通过；最终132项均已有通过证据。
日志：all-suite-release.log、public/final-regressions.log、test-catalog-final.log；不把首轮带失败输出记为全通过。
最初为与Sanitizer合计双并行而启动的单并行构建曾受控中止，随后按DCP_BUILD_JOBS=2完整构建并执行；中止日志另存single-job。

粗预留前的正式性能10场9过1未过：百万网格多结果full p95 raw6.537ms→CBOR32.844ms，
增量26.307ms，超出+20ms上限6.307ms。该组encode1.901→2.770ms（+0.869ms）、编码RSS1.078倍及独立decode RSS均通过。
其余2个Event、TL/声线/到达等7场均通过当前时间和内存门槛；完整逐场景表、5轮样本和冻结清单见performance/cbor/README.md与production证据。
不以局部编码时间通过替代完整编解码失败，不平均抵消场景，也不将旧原型数字套用最终实现。

过程中发现并修正：多结果末段17.3KiB触发字符串16→32MiB扩容，导致编码RSS1.160倍。
在原容量提示中加入受本次Limit约束、最多64KiB且不超过载荷1/16的余量后，RSS回到门槛内；没有新增物理字段检查或第二份精确BinarySize。
测试回填曾存在预分配/初始化顺序差异，已改两侧共用同一AppendNumeric及目标所有权；不公平旧轮已标superseded。
该版本仍有上述真实full时间失败；额外数组级分派诊断没有收益，未据此挑选数据或继续扩大实现。
所有失败、诊断和原始样本保留；不把当前CBOR工作区称为全部验收完成，不自动提交、发布或部署。

维护收益边界：CBOR删除自定义字节布局及重复BinarySize，但增加typed-array列块、C回调/异常边界及结构读取代码。
相关输出/读取器/API的C++物理行数1247→1504（+257，含本次12行粗预留），插件执行适配行数基本不变；Python布局读取374→217（-157），客户端相关模块整体并未减少。
标准库互通、正文自带实际shape/状态且无需请求解码已实测；插件透传、六套Record、旧TL入口和重复TaskGroup的删除属于此前独立整改。
不将协议迁移表述为求解加速、压缩或自动schema兼容。

未覆盖：aarch64/最低GCC13完整构建、Global/Scjs正式业务接入、真实跨机压力及完整依赖插桩；本次未部署、推送或自动提交。


### 完整链路额外耗时的分段诊断（2026-11-05）

对上述多结果1048576场景，隔离副本拆分编码、视图解析、回填和释放；正式五轮数据与生产实现未改。
同一诊断二进制交错3轮，每轮20次预热、50样本；以下是诊断中位数，不替代正式p95。
默认raw总5.867ms，CBOR总30.465ms；在setup后仅禁止该诊断进程的自动trim，raw5.951ms、CBOR10.611ms。
CBOR默认的编码/解析/回填为12.592/4.631/12.921ms，控制后为2.619/4.573/3.160ms。
默认CBOR每轮编码与回填分别新增6119/6149次minor fault，控制后均0；全部major fault为0。
默认CBOR释放后arena从50.83MB降至0.28MB，raw持续复用42.26MB；禁止trim后CBOR保留50.83MB。
释放本身在原计时外，但堆页归还导致下一轮重新建立/清零内存页，耗时落在后续编码和回填中。
因此完整链路的26.307ms差值主要是当前缓冲分配与同进程循环测试的内存回收交互，不能归为CBOR解析本身。
诊断仅用于归因，未修改生产分配器、未调整门槛、未将诊断控制结果代替正式失败；生产编码与客户端解码的进程边界也应与基准区分。
完整源码/命令/阶段样本/因果控制及摘要在production/full-gap-diagnostic/{REPORT.md,summary.json,controls-manifest.json}。


### 缓冲扩容的内存口径与整改（2026-11-06）

上述百万网格多结果中，约16MiB是编码正文大小，不是Binary完整路径的内存总量。
双方还回填相同的vector<double>，约24MiB；旧CBOR另有逐项预留留下的约8MiB空闲堆块。
其来源是先写TL申请约8MiB，再为TL和原场合计申请约16MiB，复制后释放旧缓冲；
释放的旧块仍处在分配器arena中。该组完整路径arena约为Binary40.3MiB、旧CBOR48.5MiB，
额外约8.2MiB；不是Binary16MiB对CBOR64MiB。arena含已分配和空闲堆块，不能与正文/回填重复相加，也不等于进程RSS。

生产现改为在写出前合计已选择、可用的五类连续数值载荷，并留4096B元数据估量；
移除对应五处逐项提示，记录Blocks/Ends与writer的有限余量策略保持。该粗估不决定线上布局或正文额度，
无新增字段表、状态、物理参数检查或全局分配器设置；相对上版净增12行。
原写出回调的检查点与实际追加额度判定保持，一次大分配提前到parts map回调之后，
因此不承诺取消前申请的容量与旧版完全相同。Release与ASan/UBSan各6项专项复验通过，
命令、摘要及范围见cbor-production/coarse-reserve-verification.json和coarse-reserve-*.log。

三轮局部诊断中，1000²、1024²、1026²网格Full中位从29.660/31.400/31.428ms降至9.509/9.832/9.981ms，
相应minor fault消失；这是中位数诊断，正式五轮p95另行复验。8个混合保留响应的整体VmHWM下降，
但全TL阶段RSS仍增加8.375MiB（5.6%），当时正文容量基本相同；不声称所有请求序列都节省内存。
通用2的幂扩容方案因邻近规模变慢及混合请求驻留增加而否决，未进入生产。


### 一次粗预留后的正式复验（2026-11-06）

生产代码冻结后按同样五轮、20次预热、每轮200样本，在CPU0顺序测量10个场景；
root的专项编译/回归已结束，采样期仅更新文档与读取证据。全部原始样本与冻结清单在
production/coarse-reserve-final/，未覆盖旧版本证据，完整表见test/FastAcoustic/performance/cbor/README.md。

原多结果1048576网格场景通过：encode p95 raw4.769ms、CBOR5.398ms；
Full p95 raw10.692ms、CBOR21.670ms（+10.977ms），中位6.007/10.414ms；
编码VmHWM为103360/103348KiB，独立解码91536/91516KiB，均通过。
这与同进程局部诊断共同支持该容量整改，但不把不同批次的p95直接相减作为精确收益。

本轮仍9场通过、1场未过，失败变为131072条Event的Full：raw33.105ms、CBOR77.440ms，
增加44.335ms，超出+20ms门槛24.335ms。其encode25.097/39.749ms（+14.652ms）通过；
全部10场的编码时间、编码与独立解码RSS通过。Event的CBOR Full分轮p95为
46.385/80.385/85.001/44.545/45.092ms，尾部波动明显；当前未定位原因，不归咎于预留改动或环境。
该整改不改变Event记录编码路径，但不能用上一批Event通过结果替换本轮失败；完整性能验收仍未完成。

本次未继续扩大生产优化或修改门槛。大规模两频两源补充fixture初始化未达到预期维度，
停止补调并列为未测，不计入科学通过；小规模真实多频/多源仍由既有FullResult回归覆盖。


### 大Event完整路径分段诊断（2026-11-06）

仅隔离测试，不改生产。复用现行EventGate和冻结生产对象，3轮×50配对样本中位：
encode raw13.479ms/CBOR23.177ms，parse0.004/0.779ms，fill15.184/15.325ms，Full28.833/39.376ms。
各阶段中位数非可加分解；稳定增量约10ms主要落在编码。另加列内边界计时，CBOR编码约23.043ms，
其中逐列收集6.914ms、写出15.908ms，Binary整个编码13.344ms；计时有扰动，不作精确净增量分摊。
CBOR32块×40列，逐列借用原核指针取值；Binary按行取齐。两侧均有局部复制，正文只差0.060%，
不能归为多一份全量模型；CBOR库payload数反而更少，不以调用数量解释增量。

正常样本encode minor fault为8641/8646，fill双方8961、major0，CPU接近墙钟；
双方都每轮分配/释放约35MiB回填。没有证据把Event原长尾归为先前TL的8MiB空闲arena问题。
追加有界追踪后CBOR Full累计750样本最大47.516ms，未复现原r1/r2的80/85ms；
原正式轮未收CPU/缺页，额外长尾仍未定位，9/10和全部失败原始样本保持。
完整源码、编译/运行命令、阶段原始状态与报告在production/event-full-diagnostic/。


### Event低成本优化候选验证（2026-11-06）

只隔离编译和测量，生产无修改。3轮、20预热、每轮50样本，CPU0顺序比较，同快照回填科学值一致。
131072条Event，4096/1024/512块的编码中位24.693/21.804/20.360ms，Full中位42.160/40.522/42.410ms。
512省编码约4.3ms但完整路径无收益；1024仅净省约1.6ms，正文多63072B、字段/块解析工作增加。
另独立测介质规则不变量外提：源码净增8行，编码23.129→22.639ms，Full42.163→42.763ms，未见完整收益。
因此本次均不合入，不扩大字段模型/抽象，也不修改门槛；原正式9/10与慢区段未定位状态保持。
只覆盖4096/131072条Event候选对照，未做全部11类、全部科学边界、跨语言性能或候选ASan回归。
完整表、摘要、源码、编译/运行命令和原始样本在production/event-optimization-20261106/REPORT.md及相邻目录。


### Event按行与按列CBOR对照（2026-11-06）

用户要求验证列式是否值得保留。本轮仅隔离原型，生产、协议、原核数据结构和消费者均未改。
比较原Binary、现列式、字段表每结果一次的标量行式、每行三组标准typed array的行式；
三种CBOR均分别对照现流式callback与同一直接buffer策略，不用逐条重复40个字段名的map制造劣势。
所有方案同源40字段、同快照/分组/精度；C++行式单遍直接回填，未先转列或构建DOM。

seed4096/131072各3轮、10预热、每轮30样本；较宽整数wide131072各3轮、5预热、15样本。
相同Release/GCC15.2、encoder17/consumer20、TinyCBOR0.6静态PIC，固定CPU0串行；全部编译先完成，
原始wall/CPU/缺页/生命周期与VmHWM保存。此为方案比较，不替代5轮200样本的正式性能验收。

131072条同buffer策略，完整中位/p95：列45.455/50.096ms，typed行51.229/59.686ms，标量行104.194/119.802ms。
wide同策略完整中位45.188/51.059/103.482ms，结论一致。typed行编码能更快，但解码抵消了收益。
正文列35411085B、标量行36153530B、typed行36963712B；wide标量行增至37166490B，另外两者固定宽度不变。

必须保留反例：4096条stream完整typed行1.654/2.119ms优于列1.967/2.803ms；
131072条stream列p95为95.577ms，差于typed行62.376ms。列三轮p95为106.900/52.282/57.913ms，
同批Binary full p95也升至69.427ms，原因未定位；不能丢弃慢轮或声称所有场景列式都更快。

标准cbor2==5.6.5（Python3.14纯后端+tag_hook/memoryview）及cbor-x==1.6.9（Node20默认GC）独立进程，
各1预热3样本观察：库解码/typed适配中位，列/标量行/typed行Python为6.995/1075.223/629.307ms，
Node为17.177/186.996/222.854ms。峰RSS分别Python88.9/221.0/270.1MiB、Node164.2/337.7/502.2MiB。
这些包含具体适配和运行时对象，不是格式固有内存下限；未测懒tag、自定义读取或Python C扩展，三样本不代表稳定p95。

49组C++字段/特殊值/分组、精确额度/少一字节/停止恢复与坏包检查通过；21对同格式不同writer字节一致。
两种行式各seed31/4096/131072及wide131072，Python/Node共16组逐值/分组对照通过。
初校准修正了行式原型用native280B提示低估typed行282B的扩容，不以此原型缺陷作最终比较；全部最终采样用312B保守上界。

工程结论为保留当前Event列式，暂不改协议；行式仍需字段映射与位置/类型分组合同，未见足以支撑消费者迁移的收益。
原正式9/10与异常长尾状态保持；没有全11类行式、HTTP/RPC迁移、ARM或原型Sanitizer/Fuzz验收。
完整报告/源码/命令/冻结摘要/原始样本：build/verification/cbor-phase1-20261105/production/row-column-20261106/。


### 性能例外批准与冻结证据重判（2026-11-06）

用户明确接受性能例外，将这部分允许差额扩大到60ms。范围仅大Event（旧正文≥1MiB或记录≥4096）
的完整编码、解码及全量回填full p95；Event encode与其它大结果encode/full仍+20ms，小结果和RSS规则保持。
run_gate.py的event_time_limit_us/evaluate_event_gate统一维护新规则；run_other.py不改，未添加生产校验或改变列式协议。

对当前coarse-reserve-final的400份原始样本报告，逐项核对1000样本p50/p95、正文和VmHWM后重判，未重跑性能或挑选轮次：

| 场景 | Binary full p95 | CBOR full p95 | 增量 | 新增量上限 | 新总耗时上限 | 余量 |
|---|---:|---:|---:|---:|---:|---:|
| Event131072条 | 33.105ms | 77.440ms | 44.335ms | 60ms | 93.105ms | 15.665ms |

10场现已接受：9项按原门槛通过、1项按批准例外接受。coarse-reserve-final原JSON/config/frozen-manifest和旧9/10结论全部SHA未改，
新结果单独写入production/accepted-event-full-60ms-20261106/{acceptance-summary.json,evidence-integrity.json,REPORT.md}。
修改前runner源码已封存，SHA与旧config一致；这不是性能改善或长尾根因已解决，不回写历史报告。

实际执行：DCP_CBOR_EVIDENCE=build/verification/cbor-phase1-20261105/production/coarse-reserve-final/event-131072
配合taskset -c 1-11 python3 -B test/FastAcoustic/performance/cbor/test_tools.py -v，10项全部通过。
回归覆盖60ms等于/超过、encode仍20ms、两种大结果判定、小结果旧规则及内存不放宽。
python3 -B .../accepted-event-full-60ms-20261106/reassess.py完成原始样本重判和旧数据完整性核对。
只变更测试判定及文档，未重复执行生产编译/全仓/HTTP/ASan；原功能/生命周期通过证据和环境未覆盖范围保持。
