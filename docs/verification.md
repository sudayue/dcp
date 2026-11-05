# v3.0.0 三项隔离修复合入验收（2026-11-05）

基线为 v3.0.0 的 `ea3b1931`，本轮验证代码为 `6951fd49`，仅包含以下三个原提交：

- `c740dac3`：退出报告端口旧捕获在锁外释放；线程创建失败恢复原端口。
- `fdd59a8a`：复制外部异常文本前限制扫描为 4096 字节；两种 ABI 超限路径补齐原始返回码日志。
- `6951fd49`：错误 JSON 输出边界替换非法或截断 UTF-8，保留既定 HTTP 状态、公开错误码及合法文本。

`codex/quality-evidence-20261031` 是独立开发线，本轮没有引入其提交。
RPC 保持 16，Model C++17 外部 ABI、成功正文及现有生命周期合同不变；原提交自带回归、夹具、链接依赖与模块说明完整保留。
验证使用独立 worktree 和复制的 Conan 缓存，未修改原工作区文件或共享依赖缓存。

## 实际命令与结果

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

## 首轮失败与完整组件补验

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

## 旧基线检查缺口与未覆盖范围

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

# 201处静态阻断诊断整改验收（2026-10-31，扩展范围）

用户在C++20升级验收后明确要求继续修复201处存量诊断。证据目录为
`build/verification/cpp20-static-fixes/`；下面是本次整改后的新结果，后文升级阶段的失败和旧结果保留。

## 修改与行为边界

- 199处optional访问诊断改为显式空值失败分支，在访问前直接建立条件；保留HTTP状态/正文/头、Job状态迁移、
  配额、回调、真实退出和失败恢复断言。没有引入通用包装或为消除提示机械拆分。
- Host.Status只读取一次拥有快照，避免跨次查询后访问临时optional；并发目录的失败分支先join有限工作线程，
  其余future/闸门/回调仍由原ScopeExit和RAII排空，未在回调里新增等待自身的Stop。
- ManagedProcess的失败回复隔离改为显式continue，仍丢弃本次连接、保留已确认状态，并按现有停止条件进入下一轮或退出。
  没有增加日志分配、状态、依赖或改变请求协议，模块README同步说明。
- InputSnapshotWriter继续用未知编码999验证拒绝、后续写入和Drain超时语义；采用仓库已有模式，
  仅该行`clang-analyzer-optin.core.EnumCastOutOfRange`例外并写明负例原因。optional未加抑制，全局检查规则未降低。

## 实际验证

| 检查 | 结果与证据 |
|---|---|
| 28个受影响CPP正式Tidy | 3个API、11个application/execution、12个其他测试、2个生产边界/枚举文件，完整现行规则均退出0；`api-tidy-debug.log`、`platform-application-execution-tidy.log`、`owned-tests-tidy.log`、`tidy-process-enum.log` |
| 当前配置182单元静态闭环 | 原201处诊断涉及28文件全部复验；其余154单元没有修改，沿用原完整分析的无阻断证据，不改写旧三组失败日志为通过；`tidy-closure.json` |
| 两配置编译 | Debug/Release全部所选消费者各67项增量构建完成，均退出0；`build-debug.log`、`build-release.log` |
| Debug全量 | 正式`run_tests.py debug --suite all -- --parallel 2 --output-on-failure`，127/127，417.75秒，退出0；`tests-debug.log`、`tests-debug-details.log` |
| Release全量 | 同入口release，127/127，341.30秒，退出0；`tests-release.log`、`tests-release-details.log` |
| Model实际安装 | 两配置新details均含同一17库摘要/元数据原文保持、两种ABI长UTF-8调用、verify、登记及停止重启换代通过，不借用上轮安装结果 |
| ASan/UBSan | 增量重建5目标，85用例全部通过，15.02秒、退出0；包含本轮枚举负例的InputSnapshotWriter；UID1000、detect_leaks/strict_string_checks/halt_on_error保持；`asan-result.json`、`asan-tests.log` |
| LSAN边界 | 唯一原有BrpcLeak.supp匹配Server::StartInternal，10次/880字节，未报告额外Sanitizer错误；有一次__asan_handle_no_return栈识别警告，未出现后续错误报告；共享Conan依赖与上下文切换仍未完整插桩，未增加抑制 |
| 格式与复审 | 33个改动手写C++文件LLVM18格式通过，检查规则有效内容与HEAD相同；新增NOLINT仅上述单行负例；`format-final.log`、`format-and-exception-final.json`；交叉复审未发现资源收尾或借用寿命退化 |

全量继续使用普通UID的独立网络环境，命令与下一节相同；两配置和Sanitizer串行执行，避免共享/tmp固定夹具互相干扰。
完整摘要见`final-results.json`。公共头、Proto、CMake依赖和编译标准没有变化，沿用升级阶段已通过的两配置依赖门禁；
原核及科学公式没有修改，13种模式逐字节对照不受本次测试失败分支整改影响，不重复未受影响的检查。

## 剩余范围

本次201处阻断诊断已收口，原始225条error/201处唯一位置清单仍作为整改前记录保留。提示级命名/复杂度诊断继续按原规则评估。
三个未配置客户端源导致`tidy --all`前置失败、旧CI调用已删除的run_cgroup_tests.py、ARM真包及完整Docker镜像验收，
仍属于上轮独立记录的范围，没有用本次结果宣称其已解决。未提交、部署或发布，用户原未跟踪目录保留。

# C++20 基线与外部 C++17 Model 兼容（2026-10-31）

本轮完成自有代码C++20迁移与功能兼容验收，不实施U01–U12。最低构建工具链为GCC/G++13，
CMake3.16+、LLVM18及依赖版本保持。实际完整构建环境为WSL/Linux x86_64、GCC15.2、CMake4.2.3、
Conan2.29.1、LLVM18.1.8。原核与Model兼容夹具严格17；其余自有/生成目标20，扩展关闭、Werror保持。

Abseil/protobuf/brpc两配置实际20重编，其余Conan依赖默认17。brpc最终recipe revision为
`751cb1b298ef6945771347f773874f26`，受控原生源码归档、审查副本、Manifest和摘要同步，未手改归档正文。
共享JSON通过唯一nlohmann目标固定CPP_11/14/17并关闭三路比较/ranges。Model保留string_ref/cstr、
默认签名、成功码、输出所有权和真实退出后卸载，不改包元数据。string_ref沿用libstdc++11 ABI。
Docker构建与运行基础按确认选择统一Ubuntu24.04，构建Python工具使用venv。

证据根目录为`build/verification/cpp20-upgrade/`。下表分别保留首轮失败和最终复验，不把重试或空选择计为通过。

| 范围 | 实际结果与证据 |
|---|---|
| 正式Release/Debug构建 | `DCP_BUILD_JOBS=2 ./scripts/build.sh release`、`./scripts/build.sh debug`退出0；`build-release-final.log`、`build-release-test-metadata.log`、`build-debug-final.log` |
| Release全量 | 正式`run_tests.py release --suite all -- --parallel 2 --output-on-failure`，127/127、394.64秒、退出0；`tests-release-complete.log`、`tests-release-details.log` |
| Debug最终全量 | 同入口debug，127/127、421.58秒、退出0；`tests-debug-final.log`、`tests-debug-details.log` |
| 声学测试夹具调整后的Release消费者 | 正式入口精确选择三HTTP拓扑及component_packages，4/4、192.38秒、退出0；`tests-release-acoustic-final.log`、对应details |
| Model混合标准与真实安装 | 两配置全量均包含两ABI、64KiB UTF-8、容量/异常/错误码、真实退出；组件消费者校验原库摘要和元数据原文、verify/登记/计算/重启/换代，两种ABI实际选路通过 |
| 科学结果对照 | 迁移前重建core/full_result，2/2；13种模式BAC在20接入层与17原核下逐字节一致；`baseline-*.log/json`、`scientific-comparison.json` |
| 两配置完整依赖门禁 | 均退出0，Debug29.53秒、Release29.79秒；覆盖标准分区、JSON宏、真实头依赖、禁链、独立链接及动态库；`target-dependencies-final-results.json`及两配置日志 |
| 离线与配方 | 16包静态、独立空缓存禁远程两配置图闭包通过；三包两配置真实20产物；两条不匹配install构建前退出6；`offline-*.log`、`dependency-artifacts-*.json`、`dependency-standard-negative.json` |
| ASan/UBSan | 4目标75用例、14.36秒、退出0；Model包/适配器/真实进程及声学完整结果；现有唯一LSAN抑制只匹配brpc::Server::StartInternal，3次264字节；`asan-result.json`、`asan-tests.log` |
| 工具与格式 | 标准/JSON门禁脚本51/51；改动7个手写C++文件LLVM18格式通过；声学CLI正反例及既有HTTP消费者41场景通过；最终差异空白检查通过 |
| GCC13最低工具链烟测 | 断网Ubuntu24.04/GCC13.3容器中atomic<shared_ptr>20编译运行、TestAlgo精确17/ABI1语法通过；`docker-gcc13-smoke.json`，不是完整GCC13依赖/DCP构建证据 |
| 跨UID权限专项 | 普通用户全量中root-only前提不满足；另在只读仓库、断网root容器运行唯一专项，1/1、退出0；`watchdog-root-container.json/log` |

全量在独立网络空间保留UID1000，避免宿主已有监听和root权限绕过文件模式：

```bash
unshare --map-current-user --net --keep-caps bash -lc '
  ip link set lo up &&
  setpriv --ambient-caps=-all --inh-caps=-all \
    --bounding-set=-dac_override,-dac_read_search env DCP_BUILD_JOBS=2 \
    python3 -B scripts/run_tests.py debug --suite all -- --parallel 2 --output-on-failure'
# Release全量使用同一命令，将debug替换为release。
```

## 必要兼容修复与首轮失败

- GCC15/C++20对旧shared_ptr原子自由函数报弃用错误；TaskStream仅改为atomic<shared_ptr>成员load/store，
  保留seq_cst、既有业务锁与快照所有权。两个测试的嵌套操作值改具名初始化，消除Release优化告警。
- 现行组件安装夹具漏声明已存在的dcp_process_signal，补齐占位目标；生产安装逻辑未改，身份库脚本39/39复验。
- 首轮网络隔离映射root导致FileStore权限测试失效，并因65534未映射触发root跨UID测试EPERM。
  改为当前UID、清空ambient/inheritable能力；FileStore专项通过，root权限专项由真实root容器补齐。
- Debug首轮四个目标失败于固定百万声线×8声源的自然退出观察；九线程直接对照中，十万声线Release0.899秒、
  Debug45秒仍未完成。内存诊断改一万声线后，断连/超时计算6.941/7.256秒、完整恢复及按位验证通过。
  据此只调整测试工作量（Debug一万/Release百万）并声明PROCESSORS9；3秒业务期限、20秒观察、120秒CTest和全部断言保持。
  证据为`debug-acoustic-*.json/log`，原失败的全量/编译日志保留，不计通过。

## 静态检查与未覆盖范围

`verify.py tidy --all --mode debug`因三个未配置文件前置失败：
`examples/FastAcoustic/DcpFastAcoustic.cpp`、`test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp`、
`test/FastAcoustic/integration/DcpFastAcousticExternalTest.cpp`。随后按真实编译数据库选择全部182个当前手写单元，
经同一正式verify入口三组检查；三组均退出1，不能计为通过。选择及输出保存在`tidy-debug-selection.json`、
`tidy-debug-part-{1,2,3}.log`。

P2：225条原始error按文件/行/check去重为201处，涉及28文件；199处optional访问、1处故意未知枚举负例、
1处ManagedProcess异常隔离catch。生产1处、测试200处，全部对应HEAD旧行，0处命中本轮新增/修改行。
三类共17条已在C++17模式针对性复现；计数是门禁诊断，不等同于201个已证明的运行缺陷。
详细位置、HEAD映射和复现命令见`tidy-existing-issues.json`。按AGENTS范围约定独立记录，建议另行整理测试成功分支和最窄例外，不降低检查规则。

P2：现行CI仍引用已移除的`test/scripts/run_cgroup_tests.py`，会阻断其自动入口；本轮未扩展修改该既有问题，
未运行远程CI。Docker完整工具stage因CMake wheel下载超时未完成；缓存apt/venv层的GCC13烟测不能替代完整产品镜像验收。
未做aarch64实机/真实Model包运行、全新空缓存全部依赖源码编译；空缓存验收是图闭包，三包真实编译复用了受控源码缓存。
Conan共享依赖未Sanitizer插桩。未提交、部署或发布，用户原有未跟踪目录保留。

# 看门狗恢复、冻结配置和在线状态（2026-10-29）

Platform、FastAcoustic 和 Model 接入原生运行记录、实例锁、初始化授权与独立 console；
看门狗持久保存意图、预算和未完成操作，异常退出后可核验接管，正常 stop/restart 保持整套停启语义。
在线所有用户直接发一次 status_query，复用运行描述、一次投影与源配置摘要，不再由 CLI 先查询 status。
配置变化、删除、不可读和身份无法确认分别展示；未知事实不冒充停止或有效运行配置。

本轮证据目录为 `build/verification/status-1029/`，旧日志保留用于定位修复过程。

| 范围 | 实际结果与证据 |
|---|---|
| 原生及部署消费者 | Release 增量构建，21/21 目标通过；final-consumers-passed.log。覆盖 Platform 配置/HTTP、Model CLI/真实进程、插件实例/宿主/runtime、监督器和部署合同 |
| 最终生命周期与状态 | 5/5 目标通过，32.83 秒；final-lifecycle.log。监督器、描述失败 stdout 仍为空、输入变化缓存失效、在线 IPC、JSON/展示及 Python 兼容 |
| 真实恢复矩阵 | 最终 25 个场景通过；final-lifecycle.log。冻结配置、启动授权窗口、在途任务/PID/UUID/日志保持、停止/重启中断、角色维护提交前后、记录损坏隔离、部分缺失及投影不可用；未确认的存活 PID 持续阻断启动、停止和安装，离线停止容忍核验期间实际退出的竞态 |
| 整代退出与安全强杀 | 主进程退出且派生进程另建进程组后仍能接管并清理；真实工具错 tick 拒绝，seccomp 注入 pidfd_open ENOSYS 后拒绝裸 PID 强杀，目标继续存活；退出码未知保持 null |
| 日志 | dcp_infra_managed_process_test 验证二进制 stdout/stderr、容量/归档和非法目标；真实 Model 在看门狗 SIGKILL 期间输出继续写入 |
| 完整包安装 | 2/2 目标通过，204.21 秒；final-package-consumer.log。package_install 与真实 component_packages，独立网络空间避免宿主默认端口冲突 |
| 真实 systemd | 最终归档通过；systemd-final/report.json、journal.log、container.json。独占 Ubuntu 26.04/PID 1 systemd/无网络容器；两次 SIGKILL 接管保留 PID/tick/UUID，独立 scope 存活，服务预算耗尽时计算仍可用，完整 restart/stop、manual 迁移与升级/卸载通过；容器已回收 |
| 查询性能 | 28 真实 Model，15 次完整 Python CLI + IPC + 投影查询，中位 0.129717 秒，P95 0.168190 秒；online-benchmark-measured.json。真实 daemon 的 check_output 调用边界计数描述次数为 0，另断言状态组装禁止描述调用 |

主要复验命令：

```bash
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite infra --suite scripts \
  --suite model --suite plugin_framework --suite platform \
  --regex '^(dcp_infra_managed_process_test|dcp_scripts_(managed_recovery|watchdog|watchdog_resources|process_groups|deployment_control|python_compat|target_dependencies|build_delivery|dcpctl_status|dcpctl_output)_test|dcp_model_(cli|process)_test|dcp_platform_(application_config|application_config_command|api_service)_test|dcp_plugin_.*(instance|runtime|host).*test)$' \
  -- --parallel 2 --output-on-failure
unshare -Urn bash -lc 'ip link set lo up && DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release \
  --suite scripts --regex "^dcp_scripts_(component_packages|package_install)_test$" \
  -- --parallel 1 --output-on-failure'
python3 -B test/scripts/test_managed_recovery.py --build-dir "$PWD/build/release" --benchmark
python3 -B scripts/build/package.py release
python3 -B test/scripts/test_watchdog_systemd.py \
  --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz \
  --evidence-dir build/verification/status-1029/systemd-final
python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release
git diff --check
```

最终归档 `build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz`，SHA-256：
`a1ed002ba6b777d37b2e3353cb125e9b57bcf53b29abd100b3f3fae90bc2cc7b`。
LLVM18 检查本次 21 个 C++ 文件格式通过；Python 3.7 部署语法和兼容回归通过。
真实生产禁链、头闭包、独立消费者链接及动态库门禁通过，见 dependencies-complete.log；首次因缺少已编译消费者产物失败，补齐要求的目标后通过。
未做全仓测试、Sanitizer、aarch64、旧内核或 Python 3.7.9 实机验证；ENOSYS 是系统调用故障注入证据。
本轮未部署或发布用户环境；首次升级必须有序停旧启新，不承诺无中断接管旧版进程。

已知未覆盖且未修复的 P2 问题：当全部业务进程已经退出，手动 `watchdog start` 会设置 daemon_stopped，
使后续恢复跳过旧监督状态及启动预算。上述自动恢复和预算回归不能证明该 CLI 入口满足“仅 restart 解除耗尽”；
后续应保留异常退出后的预算，单独验证无存活进程、额度耗尽与正常停止后再启动的入口行为。

# Platform 30 分钟调用期限与状态查询精简（2026-10-29，前一阶段）

Platform invocation_timeout 缺省值和 combined/control 示例统一为 1800 秒；显式配置继续覆盖默认值，
旧安装中显式写入的 120 秒不会自动迁移。Model 的 1800 秒默认值沿用上一阶段。
状态读取和终端展示在单次查询内复用原生描述，最多 4 路并行，不跨命令缓存；JSON 字段与层级保持兼容。
当前 v14 本机登记只有在角色、节点实例、插件身份、端点、PID 和启动代次匹配时并入实例表，
远端或无法匹配的记录继续单列，完整来源和 UUID 保留在 verbose 与 JSON。

```bash
# 当前环境 8720 已有监听者；独立网络空间避免干扰现有服务。
unshare -Urn bash -lc 'ip link set lo up && DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release \
  --suite platform --suite scripts \
  --regex "dcp_(platform_.*config.*|scripts_(dcpctl_.*|python_compat|component_packages))_test" \
  -- --parallel 1 --output-on-failure'
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite platform \
  --regex '^dcp_platform_api_service_test$' -- --parallel 1 --output-on-failure
clang-format-18 --dry-run --Werror src/platform/application/PlatformOptions.h src/platform/api/HttpGateway.h \
  test/platform/application/unit/PlatformConfigTest.cpp \
  test/platform/application/unit/PlatformConfigCommandTest.cpp
git diff --check
```

Release 增量编译通过；主验证 **6/6** 目标通过（107.06 秒），HTTP 服务消费者 **1/1** 通过（5.18 秒）。
HTTP Gateway 显式接收装配层期限，删除独立的 120 秒缺省值，默认规则仅由 PlatformOptions 维护。
配置默认值、显式覆盖及非法值、描述复用及命令间刷新、4 路读取、配置失败复用、
本机登记合并、远端保留、旧进程代次与陈旧投影不合并、JSON 无损均有回归覆盖。
真实组件测试覆盖安装、角色切换、双 Model 版本的加载和登记，明确断言两行均显示“已登记”且省去重复登记表。
Python AST、Python 3.7 兼容检查、C++ 格式和差异空白检查通过。

28 份临时 Model 配置使用真实 Release 原生 describe_config 程序，比较 HEAD 与当前实现的状态读取及渲染，
每组 3 次：中位数从 0.843 秒降至 0.151 秒，原生描述调用从 58 次降至 29 次。
组件清单和配置发现用固定夹具隔离，未计 CLI 启动和 IPC；不是目标部署机上的端到端性能承诺。
结果位于 `build/verification/status-1029/benchmark.json`；测试日志位于同目录 `tests.log`。
未运行全仓测试、真实 30 分钟算法或生产部署；已有安装需升级工具和程序，并按既有流程重启后生效。

# Model 配置显式写入 30 分钟默认执行期限（2026-10-28）

Model 正式入口将缺省 execution_timeout 调整为 1800 秒；Platform invocation_timeout 仍默认 120 秒，
FastAcoustic 和公共插件默认策略保持原值。导入及自动发现读取原生 describe_config 的有效期限，
在新生成的实例 YAML 中显式写入 execution_timeout，不在 Python 脚本维护第二份默认值。
旧配置缺失时重启采用 1800 秒；已有显式值及实例文件保持原样，不在扫描或重装时补写或覆盖。

```bash
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite model --suite scripts \
  --regex '^dcp_(model_(cli|process)_test|scripts_(package_install|python_compat)_test)$' \
  -- --parallel 1 --output-on-failure
clang-format-18 --dry-run --Werror src/plugins/model/ModelMain.cpp
git diff --check
```

Release 增量构建和 **4/4** 测试目标通过，33.90 秒，证据位于 `build/verification/model-default-timeout/tests.log`。
覆盖原生缺省 1800、显式覆盖及非法秒数，导入和发现生成字段、原生默认变化的传递、描述失败不发布配置，
以及显式 3600 秒配置在重复扫描和重装时保持原样。真实 Model 进程仍通过调用期限与看门狗故障退出回归。
修改的 Python 文件通过 AST 检查，部署脚本另通过 Python 3.7 语法检查；C++ 格式和差异空白检查通过。
未运行全仓测试、真实 30 分钟算法或生产部署；长同步计算仍需配套放宽 Job 与客户端/代理等待期限。

# YAML 调用与 Model 执行期限（2026-10-28）

Platform 开放 `platform.invocation_timeout`，Model 实例开放 `execution_timeout`。
两项均以整数秒配置，默认 120，范围 1 至 2147483；先校验再转换为内部毫秒，避免乘法溢出。
同步 HTTP、Model ABI、子调用继承期限、真实退出及其他插件配置合同保持原行为。
`describe_config` 输出有效秒数；角色/地址候选保留显式期限，导入和发现省略 Model 字段时采用默认值。

```bash
cmake --build build/release --target dcp_platform dcp_model -j4
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite platform --suite model \
  --regex '^dcp_(platform_application_config(_command)?|model_(cli|process|plugin))_test$' \
  -- --parallel 1 --output-on-failure
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_package_install_test$' -- --parallel 1 --output-on-failure
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite platform \
  --regex '^dcp_http_e2e_test$' -- --parallel 1 --output-on-failure
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite platform \
  --regex '^dcp_platform_api_service_test$' -- --parallel 1 --output-on-failure
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite model \
  --regex '^dcp_model_process_test$' -- --parallel 1 --output-on-failure
git diff --check
```

证据位于 `build/verification/yaml-timeouts/`，共 **8 个不同测试目标通过**：

- 配置与 Model 核心 **5/5**，7.84 秒，`tests-verified.log`；覆盖默认值、1 秒、长时限和最大合法秒数，
  拒绝零、负数、小数、null、布尔、容器和溢出值，配置摘要不加载库，候选生成不修改源配置。
- 真实 Model 进程验证 YAML Job 期限到达后计算槽保留、自然退出后恢复，及 1 秒看门狗触发宿主故障退出。
  测试配置值改用 chrono 类型后单独复验通过，5.65 秒，`model-process-final.log`。
- 安装配置合同 **1/1**，27.16 秒，`install-consumer.log`；真实 HTTP E2E **1/1**，0.62 秒，`http-consumer.log`；
  HTTP 服务集成 **1/1**，5.31 秒，`http-integration.log`。
- 正式二进制增量构建通过，`binaries-final.log`；正式 Platform 读取 5400 秒配置并描述为 5400，
  `long-platform.yaml`、`long-platform.json`。生成的默认配置描述为 120 秒。
- 涉及的七个手写 C++ 文件通过 clang-format-18 检查，Python 测试通过 AST 解析，差异空白检查通过。

首轮构建发现集成测试缺少 `dcp::config` 依赖，补齐后构建通过，记录为 `tests.log`。
首次完整测试 **4/5**，`tests-final.log`：新增看门狗用例错误假定 HTTP 必然收到业务超时码；
宿主故障停止可能先关闭结果流。该用例改为验证算法已进入、秒级触发与故障退出码 2，不改变生产错误分类。
未运行 Debug、全仓测试、Sanitizer、真实几十分钟算法或生产部署；客户端和代理的等待期限仍需现场配套调整。

# 噪声与混响静态身份目录接入（2026-10-28）

`config/plugin_catalogs.json` 新增显式来源 `NOISE.json` 和 `REVERBERATION.json`，
生成 SQL 共 42 条身份：传播 14、噪声 13、混响 15。混响 ID 7 的包名为 `am_reverb_p_linux_lib`，
ID 9 的 `am_reverb_p_sm_kylin_lib_IOA` 与 ID 10 的 `am_reverb_e_kylin_lib_IOA` 保持独立。
原传播目录与 Schema 12 不变，部署仍只消费已生成的 Schema/catalog SQL。

```bash
python3 -B scripts/generate_plugin_catalog.py
python3 -B scripts/generate_plugin_catalog.py --check
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_(plugin_db|package_install)_test$' -- --parallel 2 --output-on-failure
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_plugin_db_test$' -- --output-on-failure
python3 -B build/verification/model-catalog/verify_catalog.py
git diff --check
```

证据位于 `build/verification/model-catalog/`：

- SQL 生成和一致性检查通过；`generate.log`、`catalog-check.log`。
- 安装合同 **153/153**，26.47 秒；目录合同首轮 **38/39**，唯一失败为事务用例仍预期旧目录加本地身份共 15 条。
  更新预期为 43 条后，目录合同 **39/39**，7.91 秒。保留首轮与最终记录：
  `tests.log`、`tests-final.log`、`LastTest-initial.log`、`LastTest-final.log`。
  覆盖全部 42 条身份、现有噪声/混响包名的唯一映射、相近名称独立绑定与旧名称拒绝、
  原传播库补充新身份时保留既有绑定和本地身份，以及安装、重复导入和事务失败回滚。
- 专项检查确认新增目录与已对齐的来源资料一致，生成 SQL 中名称无歧义，现有 **14/14** 份模型元数据唯一匹配；
  两个修改的 Python 测试文件 AST 解析通过。见 `verify_catalog.py`、`metadata-check.log`。
- 本次范围差异空白与新增 JSON 文件格式检查通过。

本轮仅接入静态身份目录并更新消费者测试和现行文档，未修改算法宿主或执行协议。
未执行全仓构建、全量测试、正式安装或部署；缺少实际算法库和标准样例，未验证动态加载、ABI 调用和数值结果。

# 部署默认只安装与软链接支持（2026-10-28）

本轮目标：Model 允许包内有效链接，拒绝包外、断链和循环链接；安装默认不启动、不注册或开启自启，
配置角色后分别显式启动与设置自启。同步支持配置、数据、日志、管理 JSON 和数据库的稳定链接，
安装入口解析自身链接，命令入口在停止旧代前实际预留，脚本与动态库实体在发布包和安装树中统一为 0755。
保持前一轮取消的摘要门槛和原包绑定，不改变算法、ABI、线上协议或固定单服务/root 的部署结构。

新安装默认 manual；`dcpctl start` 显式启动，`dcpctl autostart enable/disable/status` 独立管理开机自启。
自启操作不改变当前进程；升级保留已选管理方式与既有自启设置，但不自动恢复进程或重新开启自启。
JSON 原子更新真实目标并保留原权限/属主，配置角色事务保留文件链接；数据库按真实路径操作。
经过或包含链接的旧运行目录保持原位，不搬动链接目标；默认卸载及 purge 不跟随链接删除外部数据。

```bash
DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_(package_install|deployment_control|watchdog|dcpctl_status|dcpctl_output|python_compat|start_stop|build_delivery|plugin_db)_test$' \
  -- --parallel 2 --output-on-failure
unshare -Un --map-current-user --keep-caps -- bash build/verification/relaxed-install/run-package-consumer.sh
python3 -B test/scripts/test_watchdog_systemd.py \
  --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz \
  --evidence-dir build/verification/deploy-install-policy/systemd-final
git diff --check
bash -n scripts/deploy/install.sh scripts/deploy/dcpctl
```

最终证据位于 `build/verification/deploy-install-policy/`：

- 官方脚本消费者 **9/9**，49.67 秒，`scripts-final.log`。首轮 8/9，数据库 CMake 隔离夹具缺少正式链接规则需要的
  brpc 库；补齐独立本地静态占位源并验证脚本执行权限后通过，没有改变生产依赖规则。
- 最终完整包消费者 **1/1**，107.96 秒，`package-final.log`。从当前源码重新打包，验证包和安装树脚本/库权限、
  摘要不更新的现场脚本适配、端口占用时只安装成功而显式启动失败收尾、离线修改角色后启动、实际 Model 库内部链接、
  三种 HTTP 拓扑、组件装卸、升级后未启动、默认卸载/复装/purge。
  新增真实外链场景覆盖安装入口、data/logs/conf、管理状态及 manifests，角色配置保留文件链接，真实进程就绪，
  purge 后外部数据库、日志和状态文件仍存在。网络命名空间保留调用用户，未停止宿主现有服务。
- 最终真实 systemd 验收通过，`systemd-final.log`、`systemd-final/report.json` 的 passed=true。
  使用已有 Ubuntu 26.04 镜像和独占无网络容器，验证默认安装无进程/服务、显式启动、开启自启时 PID 不变、
  systemd 接管后的真实启动/有限恢复/退出，以及 manual 切换、升级和卸载。未操作宿主系统服务。
- 本轮 Python 文件 AST 检查通过，部署模块另按 Python 3.7 语法解析；Bash 语法和差异空白检查通过。
  CMake 安装规则重新生成并由正式全量包消费，未改动或重编无关 C++ 业务实现；未扩展多套系统服务或指定服务用户。

# 安装取消源包摘要门槛（2026-10-28）

安装不再核对源文件和组件清单的 SHA-256，解包目录允许额外备份、说明文件；组件重装不绑定原完整包摘要、
版本或构建模式。保留实际路径、资产归属、目标系统/架构和旧进程退出检查。已安装文件摘要来自实际正文，
用于内容比较及默认卸载识别安装后的本地改动。旧安装状态的包摘要只转换为全量安装标记，写回时移除。

```bash
python3 -B scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_(package_install|deployment_control|watchdog|dcpctl_status|dcpctl_output|python_compat|start_stop)_test$' \
  -- --parallel 2 --output-on-failure
unshare -Un --map-current-user --keep-caps -- bash build/verification/relaxed-install/run-package-consumer.sh
git diff --check
```

证据位于 `build/verification/relaxed-install/`：

- 脚本消费者 **7/7**，41.63 秒；`scripts.log`。安装合同含 **146** 项方法，覆盖现场脚本适配、额外文件、
  源摘要缺失/过期、不同完整包组件重装、旧状态转换、实际安装正文的卸载基线与既有回滚/越界边界。
- 最后一次安装工具局部整理后，package_install 再验通过，19.74 秒；`initial-package-consumer.log`。
  同次真实包验收在绑定 8720 时被已有服务占用阻断，不计为通过。
- 在独立网络命名空间保留当前 UID，正式入口选择 component_packages **1/1**，103.84 秒；
  `package-consumer.log`、`package-LastTest.log`。从最终源码重新打包，在摘要不更新的情况下修改 install.sh、
  dcpctl、component_manager.py 并增加备份文件，完整消费真实安装、计算、角色切换、组件维护、复装及卸载。
  首次命名空间诊断映射 root 后触发宿主 systemd 权限检查，改用 `--map-current-user` 后通过，未修改宿主服务。
- 本次六个 Python 文件 AST 语法检查通过，部署模块另按 Python 3.7 语法解析；差异空白检查通过。
  纯部署工具变更，未重编无关 C++ 目标，未运行真实 systemd 服务验收。

# 结果额度复用原配置（2026-10-26）

按用户要求，删除补齐阶段新增的 max_result_mib YAML项及实例结果额度状态，恢复原有代码常量
`kMaxResultBytes`，从32 MiB调整为 **256 MiB**。发布、verify、describe_config、运行时与BTL1/BAC1编码
继续复用同一额度；本次更小的运行时结果限制仍生效。完整结果Python消费者默认接收额度同步为256 MiB。

Release构建通过，正式 `--inspect` 返回 max_result_size=268435456；证据为build-fixed-256.log、inspect-fixed-256.json。
执行器、combined/control_execution/multi_node三种真实HTTP拓扑及独立完整结果消费者合同 **5/5**，86.60秒；tests-fixed-256.log。
LLVM18格式、相关Python语法及本次范围差异检查通过；check-fixed-256.log。
旧补齐阶段的可配置额度用例已删除，以下补齐记录的算法/codec证据仍按原验证范围解释。

提交隔离验收：仅叠加本轮声学改动到当前HEAD，保留通用框架、内存预算和部署原状。独立构建插件及相关目标通过，核心/分配/线程池/执行器/完整结果/独立消费者 **6/6**，1.09秒；依赖守卫 **45/45**。证据为 commit-configure.log、commit-build.log、commit-tests.log、commit-guard-tests.log。

# Bellhop 有效结果补齐验收（2026-10-26）

目标为补齐原核已有有效输出的内存和 HTTP 交付，保留默认 BTL1 与原文件入口。
涉及 resources/fastaf 结果提取、声学插件/独立 codec、实例配置、示例与相关测试；不修改数值算法，
不新增内核取消/期限轮询、物理参数校验或数值分配规模上限，不修改正式 Global/Scjs，不接入 RAM/KRAKENC。

| 阶段 | 实现与兼容性 | 验收 |
| --- | --- | --- |
| 原核结果所有权 | 新增 FastAcousticRun；场、轨迹、到达、事件、宽带/阵元/碰撞按有效长度复制；恢复 HFM 文件事件入口 | 完整结果 9 个用例，包含几何直达时间、原核字段对照、NaN、HFM 顺序、宽带留存、独立请求排空与失败保持 |
| 二进制与外层入口 | BTL1 默认兼容；BAC1 类型列、块目录、小端、复数与有效性描述；仍为单个 calculate | 执行器格式选择、精确结果额度及错误回归；独立 Python/C++ 消费者 |
| 插件结果额度 | 沿用原代码固定额度，统一设为256 MiB，不增加YAML配置项 | inspect/describe确认268435456字节；真实HTTP完整交付45,300,629字节 |
| 文档与消费 | 协议模式/单位/可用性、标准库 HTTP 消费者、独立 C++ 离线解码示例 | 三拓扑逐字段对照串行原核参考；321种损坏包拒绝和跨语言摘要相等 |

主工作区当前验证证据在 build/verification/acoustic-outputs/；未使用旧隔离快照证明本轮完成。

```bash
cmake --build build/release --parallel 4 --target \
  dcp_fast_acoustic_plugin dcp_platform_timing_fixture dcp_fast_acoustic_local_reference \
  dcp_fast_acoustic_full_reference dcp_fast_acoustic_full_result_example \
  dcp_fast_acoustic_executor_test dcp_fast_acoustic_full_result_test
ctest --test-dir build/release -V --parallel 1 \
  -R '^dcp_fast_acoustic_(core|allocation|thread_pool|executor|full_result|http_combined|http_control_execution|http_multi_node|full_consumer_contract)_test$'
python3 test/scripts/test_target_dependencies.py
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

- Release 最终选择 **9/9**，90.30秒，tests-boundary.log；三拓扑各覆盖13类模式、宽带、45,300,629字节结果、两个独立语言解码器与完整HTTP消费者。BTL1继续与串行参考对照，原断连/期限后自然退出和恢复测试保留。
- 依赖守卫 **44/44** 正反例和实际编译/头闭包/链接/动态库检查通过；dependencies-unit.log、dependencies-final.log。新增codec的消费者范围独立登记，不放宽插件私有头或原核对外围的禁链。
- 旧 BTL1 标准库 HTTP 消费者合同此前当前源码 **1/1**，22.11秒，tests-http.log；未受新增BAC1解码改动影响。
- ASan/UBSan 专用 build/acoustic-asan，复用离线 Release Conan 工具链，手写/原核目标使用 `-fsanitize=address,undefined -fno-omit-frame-pointer`、`-O1 -DNDEBUG -g1`，最终完整结果目标 **1/1**（9个用例），0.91秒，asan-test-final.log；`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`、`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，未新增抑制，第三方依赖未重新插桩。

逐字段对照曾暴露普通事件短格式边界的未初始化介质数据。最终提取层新增 boundaryMediumValid，
不可用时输出NaN，避免读取并发布该垃圾字段；原核trace.cpp未因本轮补齐改变。普通事件未初始化的frequencyIndex也不交付。
早期构建阻断、配置文案断言及未初始化介质对照失败保留在初轮日志，不作为最终通过证据。

13个受改C++源/头的LLVM18格式检查、相关Python语法检查通过；声学本次范围的 git diff --check 通过。
全工作区差异检查另外报告 src/platform/CMakeLists.txt 的既有尾空白和 src/platform/api/README.md 的既有末尾空行，未改动该范围外内容。
证据为 format-final.log、diff-check-scope.log；最终纯格式调整后完整结果/独立消费者另复验2/2。

剩余边界：原核未计算速度、未留存Eigen关联和非阵列逐频源场；HFM不是最终RL；Arrivals原容量是否舍弃记录不可知。
这些信息已在BAC1元数据与现行协议明确描述。未执行全仓全量、TSan、ARM实机、跨机器实网或正式Scjs业务验收；未提交、部署或发布。

# DCP 验证约定

## 2026-10-26：生产环境 C++ 运行库版本缺失

生产错误为 Platform 配置描述命令加载 libstdc++.so.6 时缺少 GLIBCXX_3.4.32 和 CXXABI_1.3.15，
随后 systemd 启动失败。原运行闭包排除了 C++ 标准库与异常展开库；多 GCC 环境可能在编译和运行时选择不同版本。
现按 CMake 实际编译器查询运行库路径，三个组件共享 lib/ 中的版本实体与 SONAME 链接，继续使用相对 DT_RPATH。
打包先校验所有 ELF 的 GLIBCXX/CXXABI 需求，随包库不满足时拒绝生成包；glibc 与动态加载器仍由目标系统提供。
配置描述同时捕获原生 stderr，在部署错误与看门狗状态中保留路径、退出码和末尾 2048 字符。

证据目录：build/verification/install-describe-20261026/。

| 验证 | 实际结果与边界 |
| --- | --- |
| 官方构建 | `DCP_OFFLINE=1 DCP_BUILD_JOBS=4 ./scripts/build.sh release` 通过；build-final.log |
| 官方脚本测试 | `DCP_BUILD_JOBS=4 python3 -B scripts/run_tests.py release --suite scripts --regex "^dcp_scripts_(package_install\|build_delivery\|deployment_control\|dcpctl_status\|dcpctl_output\|watchdog\|python_compat)_test$" -- --parallel 2 --output-on-failure`：7/7，42.20 秒；scripts-acceptance.log |
| 定向运行库合同 | 9/9，2.757 秒；compiler-runtime-final.log。包含编译器专属路径、缺库提前失败、真实旧版本库导致加载失败、随包库覆盖旧搜索路径、两类版本门禁，以及既有打包诊断和工具检查 |
| 原生配置诊断 | 真实 Platform 的无效角色保留完整 stderr，有效配置正确返回 JSON；native-check.log |
| 全量包消费 | `python3 scripts/build/package.py release` 生成 41 项唯一资产、12.5 MiB 的 x86_64 Release 包；package-final.log。三个程序均加载包内 C++/异常库，库提供用户报告的两类版本；在 LD_LIBRARY_PATH 指向旧库时，Platform describe、声学 inspect 和 SQLite 查询仍通过；package-check.json |

仅验证本机 Linux x86_64；未执行生产 ARM 安装、systemd 启动或完整项目启停，不修改现有部署和系统库。
生产环境需用相应架构且符合目标 glibc 基线的工具链重新生成安装包；当前结果不代表生产安装已经恢复。

## 2026-10-26：普通用户在线只读运维查询

看门狗在线时开放 status、watchdog status、plugin list、role show；服务端按 SO_PEERCRED
保留管理命令的所属用户/root 授权。完整状态和展示信息由看门狗读取，安装状态、PID 文件仍为私有文件；
显式 runtime-db 路径由查询用户读取，IPC 不接收文件路径。离线仍按文件权限查询。
请求保留 64 KiB 上限，查询响应独立限制为 4 MiB，超限明确失败。

证据目录：build/verification/dcpctl-readonly/。本轮只修改部署工具、相应合同测试和现行文档。

| 实际命令及范围 | 结果与边界 |
| --- | --- |
| `python3 -B scripts/run_tests.py release --suite scripts --regex "^dcp_scripts_(watchdog\|deployment_control\|dcpctl_status\|dcpctl_output\|package_install\|python_compat)_test$" -- --parallel 2 --output-on-failure` | 首轮 5/6；看门狗唯一失败是原测试仍断言 socket 为 0600，已随新合同改为 0666；其余五项通过。见 tests.log |
| 同入口选择 `^dcp_scripts_(watchdog\|python_compat)_test$` | 2/2，22.03 秒；看门狗共 63 项方法，普通用户执行时跨 UID 专项跳过，另在 root 下验证。覆盖管理拒绝、查询响应超过 64 KiB 及 4 MiB 超限失败。见 tests-final.log |
| 同入口选择 `^dcp_scripts_(dcpctl_status\|dcpctl_output\|deployment_control\|python_compat)_test$` | 最终状态关联及参数类型调整后 4/4，0.41 秒；保留同名旧代隔离、显式投影及合法 platform 插件名行为。见 status-final.log |
| root 下运行 `python3 -B test/scripts/test_watchdog.py WatchdogTest.test_root_watchdog_serves_unprivileged_cli_without_exposing_private_files WatchdogTest.test_other_users_can_query_but_cannot_dispatch_management_commands WatchdogTest.test_readonly_query_response_has_an_independent_bounded_capacity` | 3/3；临时部署中 UID/GID 65534 的状态表格、JSON 和 watchdog status 成功；不能读取 0600 安装状态文件，stop 退出 1、stdout 空且给出 sudo 命令；其余管理操作及未知命令经 IPC 拒绝。见 root-permissions.log |
| 修改的 Python 文件语法检查、部署源码 Python 3.7 AST 解析及 `git diff --check` | 通过；运行环境 Python 3.14，兼容目标仍为 3.7.9+ |

真实跨 UID 测试只使用临时布局和仿真子进程；systemd 实包验收脚本已同步新合同，本轮未运行该验收。
未重新构建 C++、制作安装包、升级或重启 /opt/dcp，未提交。用户现有声学、组件安装等无关改动保留。


## 2026-10-26：通过并发与业务容量限制替代内存预算

本轮移除进程和单任务内存估算、预留、计费及等待；Model 工作区、声学固定工作额度、
JSON DOM 和编码驻留估算一并删除。首次执行与父任务恢复使用原有 RuntimeActivity 和 FIFO 队列。
既有 max_running、会话、队列数量/字节、正文/结果长度、HTTP 入口许可、期限和真实退出合同继续有效。
进程监督保留独立 POSIX 会话、同组清理和 RSS 观测，模块改名为 process_groups；无内存控制器依赖。
HTTP 指标不再提供预算和计费；HTTP v4 业务正文、RPC 版本和 Model ABI 保持不变。

证据目录：build/verification/concurrency-only-20261025/。以下历史章节中涉及内存预算、驻留估算、
旧资源控制模块及系统控制器的命令和结果均已退役，不能作为当前实现通过证据；其余历史事实按原范围保留。

| 检查 | 实际结果与边界 |
| --- | --- |
| 官方 Release 构建 | DCP_OFFLINE=1 DCP_BUILD_JOBS=4 ./scripts/build.sh release，退出码 0；build-final.log |
| 官方七模块消费者 | contracts、infra、transport、platform、plugin_framework、model、fast_acoustic：105/105，198.03 秒；tests-final.log。包含并发满时排队与释放后继续、FIFO 和父任务恢复、队列满拒绝、取消/超时/停止、旧实例隔离、正文移动、冷输入预取、文件回滚、慢客户端及解析边界 |
| 官方部署脚本集合 | 11/11，43.63 秒；scripts-final.log。覆盖 process_groups、watchdog、watchdog_resources、deployment_control、package_install、dcpctl_output/status、dev_entrypoints、build_delivery、target_dependencies、python_compat；build_delivery 内一项 Debug CMake 故障注入因未配置 Debug 依赖跳过 |
| 配置及 CLI 边界 | 19 项描述与参数检查通过；旧 YAML 字段的错误类型也不再读取或输出，四个旧 CLI 参数均拒绝；native-contracts.log。未启动服务 |
| 依赖、格式和脚本语法 | 生产禁链、实际头依赖、独立测试链接及动态库检查通过；99 个受改手写 C++ 文件 clang-format-18 检查、相关 Python compileall 和 git diff --check 通过；dependencies-final.log、format-final.log |
| 本地安装包与残留 | scripts/build/package.py release 成功，38 项唯一资产；安装包及解包缓存已刷新。557 个活动源码、当前文档及缓存文件和包内 36 个普通文件扫描无退役字段、预算类型、估算工具或旧模块活动引用；package-final.log、residual-final.log |

~~~bash
DCP_OFFLINE=1 DCP_BUILD_JOBS=4 ./scripts/build.sh release
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic -- -j1
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_(process_groups|watchdog|watchdog_resources|deployment_control|package_install|dcpctl_output|dcpctl_status|dev_entrypoints|build_delivery|target_dependencies|python_compat)_test$' -- -j2
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
python3 scripts/build/package.py release
~~~

初轮三个传输消费者仍断言预算不足后自动落盘；已改为热正文所有权和显式冷结果接收，
保留取消后的正文寿命、文件失败/回滚和单次完成验证。最终以 105/105 为准，初轮日志不算通过证据。
删除的预算专用库、测试二进制及旧 Python 缓存已清理，Ninja 依赖缓存已压缩，历史日志和本次旧配置审计输入按证据保留。
完整安装启动消费未执行：127.0.0.1 的 8710、8720、8730 已被原服务占用；保留原服务，未为验收停止或替换它们。
未执行完整 Debug、全仓、ARM、实网或本任务专属 Sanitizer；声学并行任务的独立结果按其自身记录，不算本任务证据。
工作区既有声学、完整结果、模型自动发现及其他无关改动保留；未提交、部署或发布。

## 历史记录（内存预算机制已退役）：2026-10-25 单字段内存软预算与独立 POSIX 进程组

本轮仅保留 memory_max_mib 作为进程受管软预算；Model 的 working_memory_mib 继续表示单次算法工作区。
删除系统内存硬边界校验、控制器/挂载解析、委派参数、服务与容器配置、旧测试包装器及专用测试。
调度前一次预留输入、工作区与候选结果，不足则在有界队列等待；HTTP 正文和根结果接收让出 bthread 等待。
首次内存等待不启动算法看门狗，父任务等待子调用及恢复额度时暂停算法看门狗；原调用期限、取消、停止仍生效。
内存触限不会请求进程重启。软预算只覆盖受管分配，不等于 RSS，也不保证环境整体内存永不耗尽。
进程监督改为独立 POSIX 会话及同组成员核对，按 PID/启动 tick 隔离旧组，正常停止后继续清理同组派生进程；
受监督程序不得主动脱离会话。配置、协议正文、实际退出与完成通知的既有所有权继续保留。

证据目录：build/verification/soft-memory-20261025/。以下历史章节涉及旧硬边界或特权委派包装的命令与结果已退役，
不能据此恢复当前已删除的入口，也不能作为本轮通过证据；其他任务记录按其原范围保留。

| 检查 | 实际结果与边界 |
| --- | --- |
| 官方 Release 构建及后续消费者构建 | 三个正式程序构建通过；最终串行消费者由官方 run_tests.py 构建，末尾清理测试中无效的重复赋值后，又重新编译相关测试目标，行为保持不变 |
| 七模块消费者串行运行 | **104/104 通过，220.90 秒，无跳过**；包含正式 Model、HTTP、三种声学拓扑、四种嵌套/取消拓扑及生命周期；consumers-serial-final.log |
| 新内存排队/父子调用/根结果集中回归 | **4/4** 目标通过；覆盖释放后继续执行、等待超时保持 Runtime 可用、停止排空、父工作区持续计费及等待子任务不导致故障；queue-regressions.log |
| 部署脚本消费者 | 官方 **7/7** 目标通过；内存配置、监督退出、部署控制、安装和状态输出；scripts-final.log。随后清理无用的旧状态参数与旧测试统计字段，进程组和部署控制分别复验 9/9、31/31 通过 |
| 最终同步边界复核 | 预取检查和调度失败归还使用同一输入锁；源码修正后运行时、子调用与统一执行 **3/3** 复验通过，4.14 秒；三个正式程序随后重新链接；final-lock-tests.log、native-final.log |
| 真实监督器生命周期 | **60/60** 通过；使用真实独立 POSIX 会话，包含取消启动后的所有权、有限重启、正常停止和派生资源排空；watchdog-posix-final.log |
| 无特权进程组验证 | **9/9** 通过，无跳过、无资源告警；覆盖超出软预算仍存活、同组派生进程与独立兄弟进程隔离、主进程先退出、超时及 pipe 排空、PID 复用和非 UTF-8 进程名；process-groups-final.log |
| 安装包消费 | 三角色配置、**38 项资产、12 个运行库实体和 6 个 SONAME 链接**的包内容检查通过；完整测试在准备端口冲突场景时因 127.0.0.1:8720 已有监听而失败，未终止该既有服务；package-consumer.log。不能记为完整安装消费通过。最终三个程序重新链接后，已重新生成本地全量包（38 项唯一资产，11.5 MiB）；package-final.log |
| 依赖、格式和静态收尾 | 目标依赖守卫、37 个受改 C++ 文件的 clang-format-18 检查、相关 Python py_compile、git diff --check 通过；src/scripts/test/cmake/config/docker、当前入口 README 与架构/参考文档的旧控制器/入口扫描无残留；dependencies.log |

最终串行命令：

~~~bash
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic -- -j1
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --regex '^dcp_scripts_(resource_control|memory_configuration|watchdog_resources|deployment_control|package_install|dcpctl_output|dcpctl_status)_test$' -- -j2
python3 test/scripts/test_watchdog.py
python3 test/scripts/test_resource_control.py
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
~~~

首次并行七模块运行曾有五个失败：两项旧“内存不足立即失败”断言已按等待合同迁移；
一项捕获析构通知先于会话租约实际退额的测试竞争已修正；两项声学长计算等待超时保留在 consumers.log，
最终串行三拓扑全部通过。不同阶段结果不相加，完整消费者以 104/104 的串行记录为准；之后只补齐预取与预算归还的同步边界，并按上表复验 3/3，不合计为 107 个独立目标。
本轮未执行真实 systemd 容器、宿主安装/部署、ARM 或 Sanitizer；未提交或发布。
工作区中其他声学与自动发现改动保留，本记录不将它们归为本轮实现。

## 2026-10-25：Model 原位自动发现与立即扫描

本轮仅修改部署脚本及其消费者：看门狗启动后立即扫描一次，此后每轮结束等待 30 秒；
`dcpctl plugin scan` 立即执行同一发现流程。原位包校验通过后发布实例 YAML 和启用意图，
正式实例独立加载和登记；已有配置、禁用意图和失败重试额度保留。

证据目录：`build/verification/model-autodiscovery-20261025/`。

| 检查 | 实际结果与边界 |
| --- | --- |
| 定向 unittest 驱动：ModelDiscoveryContractTest 全部方法、六个 Watchdog 扫描方法及两个 CLI 展示方法 | **18/18 通过**；`focused-regressions.log`。覆盖首次/周期/立即扫描、重复扫描、坏包、名称与符号链接、事务失败、配置刷新恢复、control、停止竞争及禁用保持 |
| `PYTHONPATH=test/scripts python3 -m unittest test_package_install.ModelDiscoveryContractTest test_package_install.ModelImportContractTest test_watchdog.WatchdogTest.test_scan_recovers_published_intent_after_configuration_refresh_failure -q` | **27/27 通过**，包含既有 Model 导入兼容性 |
| 正式 Release 程序的临时独立安装布局与空闲端口验证 | 启动发现、实际等待 **30.109 秒**后的周期发现、CLI 立即扫描、坏包隔离均通过；三个 Model 实例实际出现在本机登记投影，禁用与看门狗重启后配置/端口保持且不重新启用，静态库字节不变；`native-results.json` 与 `native-logs/` |
| 最终统一入口：`--regex '^dcp_scripts_(package_install\|watchdog)_test$'`，另以 `--regex '^dcp_scripts_(deployment_control\|dcpctl_output)_test$'` 验证 | **四个相关目标分两批全部通过**；安装/看门狗批次 **2/2**、79.09 秒，见 `final-consumers.log`；命令接线/展示批次 **2/2**、0.32 秒。旧安装器和取消启动夹具已随工作区原有改动更新 |
| 提交隔离快照：HEAD 加本次自动发现补丁 | **34/34 通过**，包括 18 项新增回归和 16 项既有 Model 导入测试；确认不依赖并行资源控制等未提交改动，见 `commit-isolated.log` |
| 七个涉及 Python 脚本的 `ast.parse(..., feature_version=7)`、`git diff --check` | 通过；语法检查不等同于 Python 3.7 运行时验收 |
| `python3 scripts/run_tests.py release --suite scripts --regex '^dcp_scripts_(package_install\|deployment_control\|dcpctl_output\|python_compat)_test$' -- --parallel 2 --output-on-failure` | 首轮 **2/4 目标通过**；deployment_control、dcpctl_output 通过。package_install 的既有安装器 mock 参数数量与新接口不一致（两项子用例）；python_compat 的旧 v1 OOM 夹具与当前进程组机制不一致。见 `script-contracts.log`，不计为本轮全绿 |
| `python3 scripts/run_tests.py release --suite scripts --regex '(package_install\|deployment_control\|dcpctl_output\|watchdog_test)$' -- --parallel 2 --output-on-failure` | 实际仅选中 watchdog 一个目标，59 项方法中一项既有取消启动夹具仍引用已移除的 SimulatedGroup，目标失败；不能把该选择称为四套件验证 |

上述首轮旧夹具问题来自工作区同时进行的资源控制接口切换，安装器和看门狗目标已完成最终复验。
范围外 P2：PythonCompatibilityTest 的旧 v1 OOM 方法与当前进程组退出机制不一致，首轮超时；
影响该兼容测试目标通过，建议由资源控制切换同步更新其合同和夹具。本轮仅做七个涉及脚本的 Python 3.7 语法检查，未把它当作完整运行时兼容通过。
正式全量安装包消费者已补充原位放包、立即扫描和真实双版本登记断言，但本轮未运行整条
`dcp_scripts_component_packages_test`：默认 8710/8720/8730 端口已有服务，未为测试停止这些服务。
本轮未修改 C++/RPC 协议、未跑全仓或 Sanitizer、未部署现有环境。

## 2026-10-25：恢复原参数语义、线程配置和 Bellhop 文件兼容接口

本轮删除算法副本新增的物理预校验、DOM/数值容量估算及 maxWorkBytes 参数；NumRays=0 交原解析器自动估算。
内存 TL 入口在解析前设置模式，显式和缺省 Coherent 的自动估算一致。原解析器自己的检查和异常保留。
恢复原七参数 Bellhop 文件接口，保留原解析/run及多频 TL 路径，与内存入口共用声强/平滑/TL转换。
内存/HTTP结果仍仅适配单频矩形 TL；HFM/Ray/Arrivals 结果尚未适配，不宣称新增这些操作。
取消 1–8 策略上限；max_running 默认8，决定实际活动容量、共享池和实例发布容量，仅保留原核int表达边界。
trace.cpp 的 findroot 恢复原版，整文件与 Global 一致；未在副本修正原指向性端点/表外行为。

证据目录：`build/verification/fastaf-interface-20261025/`。

主工作区首轮官方测试在配置阶段被进行中的无关预算重构阻断：DcpModules/目标清单已删除
ProcessMemoryBoundary 登记，但被跟踪的源文件仍在，职责门禁报告未登记生产文件。
保留该文件及所有并行改动，改用固定 `2ce0d1e1` 基线展开隔离源码，覆盖本轮声学生产及测试文件。
Main 和 HTTP 系统脚本从该基线定点合入声学修改，保留基线预算/进程边界合同，避免混入半完成的软预算变更。
`snapshot.json`、`snapshot-checksums.json`、`isolated-main.cpp`、`isolated-http.py` 记录验证对象。
这些结果证明隔离组合的声学行为，不代替当前并行预算重构完成后的主区集成验收。

| 实际检查 | 结果与边界 |
| --- | --- |
| 隔离配置复用现有 Conan toolchain，执行官方 `run_tests.py release --suite fast_acoustic --regex 'core|allocation|thread_pool|executor' -- -j4` | **4/4 CTest、44 个 GTest 用例通过**；含 NumRays=0、16线程求解、9线程池、文件/内存结果、同频双频点文件兼容、失败保持、并发/排空；`isolated-configure.log`、`isolated-unit-integration.log`、`isolated-unit-detail.log` |
| 隔离真实进程首轮 `--regex http_` | 消费者合同 **1/1 通过**；三拓扑因复制了并行软预算夹具、缺少基线要求的 managed_memory_bytes，在进入业务前失败；保留 `isolated-http-initial.log`，不算三拓扑通过 |
| HTTP脚本改为基线＋本轮声学修改，独占cgroup重跑三拓扑 | **3/3 通过，无跳过**；实际实例 max_running=9/线程日志9，describe支持16（显式提供足够预算），NumRays=0及缺省Coherent HTTP成功，保留BTL1数值、断连、504、自然退出及恢复；`isolated-http.log`、`isolated-http-detail.log`、`natural-completion.json` |
| 主区格式/语法/差异 | 所选Main/插件/测试的 `scripts/verify.py format`、根FastAcoustic.h/.cpp的LLVM18检查、HTTP脚本py_compile、`git diff --check`通过；trace.cpp与bhc_params.h均与Global原文件cmp一致 |

隔离系统验证使用官方入口（root只创建/回收独占测试cgroup，服务以ss执行）：

```bash
cd build/verification/fastaf-interface-20261025/source
python3 test/scripts/run_cgroup_tests.py --user ss -- env DCP_BUILD_JOBS=4 \
  python3 scripts/run_tests.py release --suite fast_acoustic \
  --regex 'http_(combined|control_execution|multi_node)_test' -- -j1
```

本轮声学隔离组合共 **8 个 CTest 目标通过**，消费者合同通过后没有重复运行。
文件同频双频点用例只验证原接口保留，不作为一般宽带科学正确性证明。
未运行全仓、Sanitizer、ARM、正式Global业务或部署后的延迟基准；本轮未提交或部署。

## 2026-10-25：恢复声学原核自然完成与原声线跨步分配

本轮删除 FastAcousticControl、取消/期限状态、executionControl 指针及追迹/后处理轮询；
FastAcousticLocal 仅显式接收现有工作字节额度。TL 恢复 threadId 跨步分配，不再按 32 条声线分轮提交。
每请求 TaskGroup、future 异常收集、构造 RAII、物理/容量检查及数值修复保留。
Model ABI 本来不接收取消控制，本轮未修改。HTTP 请求仍可超时/断连，原核自然返回后才归还实际资源。

证据目录：`build/verification/fastaf-restore-20261025/`。

| 检查 | 本轮结果与边界 |
| --- | --- |
| `DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release --suite fast_acoustic --regex 'core\|allocation\|thread_pool\|executor' -- -j4` | **4/4** CTest、44 个 GTest 用例通过；覆盖原线程分工、数值容差、失败保持结果、分配/提交异常、组独立等待、并发求解和工作线程不查询停止；`unit-integration.log`、`unit-integration-detail.log` |
| `cmake --build build/release --target dcp_fast_acoustic_plugin dcp_fast_acoustic_local_reference dcp_platform_timing_fixture --parallel 4` | 三个相关生产/测试消费者构建通过；`http-build.log` |
| 独占真实 cgroup 的首轮 `--suite fast_acoustic --regex http_` | 普通 HTTP 消费者合同 **1/1 通过**；三拓扑首轮失败记录保留于 `http-system-initial.log`：combined 仍运行旧 actual_threads=3 断言；另外两拓扑原百万声线夹具约 0.9 秒完成，未超过 3 秒测试期限，正常返回 200 |
| 修正线程断言、超时夹具增加至 8 个声源后，仅重跑三拓扑 | **3/3 通过**，86.76 秒，无跳过；保留 504/timeout 断言，断连/超时后等原核完成日志及 active_calls/awaiting_execution_exit/records 归零，再验证完整 BTL1 恢复；`http-system.log`、`http-system-detail.log`、`natural-completion.json` |
| 格式、语法与原始副本 | 所选手写消费者的 `scripts/verify.py format`、根 FastAcoustic.h/.cpp 的 LLVM18 检查、HTTP 脚本 py_compile、`git diff --check` 通过；bhc_params.h 与 Global 原版 `cmp` 一致；正式算法调用链无取消控制符号残留 |

真实进程验证命令（root 只创建并回收本次 UUID cgroup，测试服务以 ss 执行）：

```bash
python3 test/scripts/run_cgroup_tests.py --user ss -- env DCP_BUILD_JOBS=4 \
  python3 scripts/run_tests.py release --suite fast_acoustic \
  --regex 'http_(combined|control_execution|multi_node)_test' -- -j1
```

当前完成范围为声学相关的 **8 个 CTest 目标全部通过**（首轮通过的消费者合同不重复运行）。
未运行全仓、Sanitizer、ARM 或重新部署后的延迟基准；本轮日志不能替代同条件性能对比。
尚待讨论：参数/容量校验的去重与外移、NumRays=0 自动估算准入、线程上限与并发数绑定、
旧根入口和附带输出范围、指向性表外外推语义。
验证在包含既有 cgroup/MiB 改动的工作区执行；本次提交仅包含声学回退及相关测试/文档，未部署。

## 2026-10-25：cgroup v1/v2 自动兼容与部署内存 MiB 配置

本轮启动器和原生边界校验按进程实际 memory controller 选择 v1/v2，并解析挂载根、转义路径及混合层级。
v2 保留 memory.max=H、memory.swap.max=0、memory.oom.group=1；v1 使用 memory.limit_in_bytes=H，
主机启用 swap 时必须有 memory.memsw.limit_in_bytes=H，未启用 swap 时 memsw 可选。
v1 的 swappiness=0 只表示回收偏好；停止和 OOM 后的整代收尾使用 memory/freezer 配对叶，不宣称有 v2 的原子 OOM 组杀语义。
H/M/W 的部署输入改用整数 MiB（1 MiB=1048576 字节），兼容旧字节字段但拒绝同一额度同时使用两种单位；
内存字段缺失时使用默认额度：Platform H/M=2048/1024 MiB、声学 H/M=4096/3072 MiB、
Model H/M/W=2048/1024/256 MiB；部署 CLI 和 Model 导入同样合并默认值与单项覆盖值。
合并后仍校验 0<M<H、Model 的 0<W<M 和任务容量，同一额度的 MiB/bytes 冲突仍拒绝。
内部预算、原生描述和 JSON 结果仍为字节，各实例使用自己的默认或覆盖额度，不统一强制所有实例的上限。

随后核查实际启动入口发现，`resource_control.main` 中 `_enter(...)` 错误缩进在参数失败的 `raise` 后，
导致合法 `--enter` 解析后直接返回 0，未执行入组和 exec；本轮已修复该接线错误。
此前 **18/18 CTest 和 87/87 ARM 用户态测试没有覆盖合法 CLI 的完整调用链**，只能作为其源码阶段的局部证据，
不能证明实际启动入口可用。新增回归从真实 parser 进入真实 `_enter`，在 v1/v2 文件系统夹具中核对入组、校验和 exec 边界；
这些用例仍不是真实内核测试。

历史阶段单独保留：入口修复前的 18/18 CTest 与 87/87 ARM 用户态结果分别见
`/tmp/dcp-cgroup-mib-focused-tests.log`、`/tmp/dcp-cgroup-mib-py37-final.log`，未覆盖合法 CLI 的完整调用链。
入口修复后的四套件 4/4、ARM 共 108 项中 100 通过/8 跳过，分别见 `/tmp/dcp-cgroup-entry-tests.log`、
`/tmp/dcp-cgroup-entry-py37.log`；该阶段重新打包并核对启动器与源码一致，见 `/tmp/dcp-cgroup-entry-package.log`。
以上均属于**内存默认额度整改前**的源码阶段，不作为新增缺省行为的通过证据。

下表为默认额度整改后的最新验证。候选快照以 `513d0a30` 加本次相关修改构造，排除暂停的旧服务清理改动。
不同源码阶段的通过数不相加，普通测试也不代替真实内核验收。

| 实际检查 | 结果与证据 |
|---|---|
| `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release` | 通过，24 步完成正式 Release 构建并重链三个程序；`/tmp/dcp-cgroup-default-build.log` |
| 官方 `scripts/run_tests.py release` 的定向 CTest 集合 | **18/18**，36.47 秒；包含 YamlReader、MemoryBudget、ProcessMemoryBoundary、PlatformConfig、PlatformConfigCommand、PluginProcessOptions 六个 C++ 消费者与十二个脚本测试；`/tmp/dcp-cgroup-default-tests.log` |
| 独立候选快照的 ModelImportContractTest、deployment_control 和 memory_configuration | **63/63** 通过；覆盖默认额度、单项覆盖、旧字节兼容及部署消费者，不包含暂停的旧服务清理；`/tmp/dcp-cgroup-default-candidate-tests.log` |
| 同一候选快照的 ARM Python 3.7.9 用户态兼容及入口回归 | 共 **114 项：106 通过、8 项真实 cgroup 专项因缺少委派根跳过**；包含 v1/v2 实际 parser→`_enter`→exec 边界夹具，未将跳过项或用户态结果写成真实内核通过；`/tmp/dcp-cgroup-default-py37.log` |
| 官方 `scripts/run_tests.py release` 选择 `dcp_model_cli_test` | CTest **1/1** 通过，1.07 秒；底层运行 30 个测试方法，其中 **51 个 verify/run 子用例因缺少真实委派根跳过**，不视为真实 Model 执行通过；`/tmp/dcp-cgroup-default-model-cli.log` |
| ModelProcess 原生消费者目标 | 已重新编译并包含默认额度 verify 回归；本轮未执行该进程集成目标，不能从编译或有跳过的 CLI 结果推定真实启动、运行和停止通过 |
| 九个所选 C++ 实现/测试单元 LLVM 18 tidy | 退出 0，保留既有复杂度等提示级诊断；`/tmp/dcp-cgroup-default-tidy.log` |
| 十二个受改 C++ 文件 clang-format-18、`git diff --check` | 通过；格式与差异检查不替代上述行为验证 |

**默认额度整改后没有重新生成安装包。** 当前只交付本地源码提交；现有 `build/dist/` 归档仍是默认额度整改前的入口修复阶段产物，
不能作为最新缺省行为的交付结果。

真实内核验证边界必须单独保留：

- **真实 v2 特权容器测试未执行、待批准。** 自动审批拒绝了 `--privileged` 容器请求，理由是该选项授予广泛宿主设备和内核权限，且用户没有明确批准该高权限容器；不能把准备好的夹具、镜像存在或普通测试通过写成真实内核验收通过。
- **尚无真实 v1 内核验收。** 当前宿主只读核对为 `6.18.33.1-microsoft-standard-WSL2`，`/proc/config.gz` 显示 `CONFIG_MEMCG=y`，但 `CONFIG_MEMCG_V1` 未启用；该内核无法提供真实 v1 memory 控制器，因此当前宿主不能完成真实 v1 验收。ARM Python 3.7.9 容器只验证目标用户态解释器与文件系统夹具，不提供 v1 memory/freezer 控制器的真实资源限制、OOM、冻结或派生进程清理证据。
- 原生边界夹具及 watchdog 的阶段回归不代替真实 v1/v2 内核行为，也不代替最终源码阶段的进程消费者验证。

## 2026-10-25：架构简化整改

逐项问题、改动、兼容性及测量见 [审查整改报告第 9 节](reviews/architecture-simplification-2026-10-25.md#9-用户授权整改2026-10-25)。
本轮修正子任务容量错误分类、结果确认公平性和普通 HTTP 响应发送寿命；删除无消费者统计、FileStore 持久/TTL 分支与 Job 清扫镜像，按控制角色装配临时缓存，并保留几何扩容的提交前分配保证。
目录展示按可用普通预算确定最多 256 个容量 profile、每份预留 256 KiB、最多 64 MiB，最终正文不超过 16 MiB；超限整体返回 503，单插件详情先过滤。
无待确认报告时，ExecutionTracker 使用同锁计数进入事件等待，保留有界历史和有工作时原扫描。

```bash
# root 创建本次独占 cgroup，构建及测试进程以 ss 执行
python3 test/scripts/run_cgroup_tests.py --user ss -- \
  env DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic \
  -- --parallel 2 --no-tests=error
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --regex '^dcp_platform_execution_outcome_flow_test$' -- --parallel 1 --no-tests=error
cmake --build build/release --target dcp_platform dcp_fast_acoustic_plugin \
  dcp_model dcp_platform_node_route_index_benchmark --parallel 4
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

最终全消费者运行 104 项（无 CTest/GTest 跳过），103 通过、1 项因并行测试共用默认投影目录而启动失败，92.16 秒。
保持生产代码不变，唯一失败目标串行复验 1/1 通过，1.79 秒；104 个目标分批通过，不记为单轮全绿。
本次实际覆盖正式 Model、声学 HTTP、combined/control+execution、多节点和四种嵌套拓扑。
422 个源码/测试/构建入口在全消费者运行期间摘要不变；其后仅修正性能探针的临时 variant 引用并单独构建。
三个正式程序、探针消费者及目标依赖守卫通过。

独立 FileStore/Payload ASan+UBSan+LSan 两目标 2/2 通过，生产与测试源码均已确认插桩，无新增抑制。
14 个修改的生产实现 LLVM 18 tidy 退出 0（保留基线非阻断提示），最后修改的交付调度实现另行复验；
41 个修改的 C++ 文件格式检查、本地文档链接及 `git diff --check` 通过。

同机诊断：1023 个子任务的 children vector 分配 1023→11 次、迭代器搬移 522753→1023；
65536 条已确认历史的两次 3 秒空闲 CPU 159.7/162.0 ms→0.657/0.668 ms；不外推为生产吞吐保证。
最坏合法目录字段的新增构造分配峰值 36.67 MiB，256 profile 的正文 13.97 MiB、字符串 capacity 16.66 MiB，
因此发送租约按 capacity+1 保留，不能只按正文长度计费。

完整命令、失败过程与通过结果位于 `build/verification/architecture-simplification-implementation-2026-10-25/`。
未运行 TSan、完整 HTTP/插件链路 Sanitizer、跨机负载、ARM 实机及部署/发布；P3 默认投影目录测试隔离问题单独记录，未扩大整改。


## 2026-10-25：已引入三方库复用整改

完整逐模块结论见 [审查与整改记录](reviews/third-party-reuse-2026-10-25.md)。
本轮复用 brpc 原生 SIGTERM 配置、SQLite finalize/errmsg、butil ScopeGuard/UTF-8 截断和 nlohmann JSON 字符串编码；
不升级依赖、不改协议/数据库格式或科学公式。有限 message 采用与 TaskStream 一致的库尾部策略，
允许额外裁掉超限边界的非字符/非法序列，未超限或内部文本保持；diagnostics 独立按 bytes 截断。
声学报告修复遗漏控制字符与非法 UTF-8，字段顺序与八位小数文本不变。

最终消费者命令：

```bash
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic -- -j4
cmake --build build/release --target \
  dcp_platform dcp_fast_acoustic_plugin dcp_model dcp_platform_timing_fixture --parallel 4
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

- 最终选择 104 个 CTest，失败 0，28.15 秒。CTest 报告 81 个 Passed、23 个 Skipped。
- 实际有运行验证的通过目标是 **80 个**：`dcp_model_process_test` 虽外层 exit 0，内部 15 个 GTest
  因未提供独立 `DCP_TEST_CGROUP_ROOT` 全部跳过，不能记作通过。23 个 CTest 跳过同属正式进程/多拓扑 cgroup 条件缺失。
- 新增八项 GTest 实际通过：启动装配期间 SIGTERM 一项、子任务准备信用回收一项、三种 JSON 报告编码三项、
  消息截断与二进制诊断三项。既有投影锁争用/事务恢复、任务/流生命周期和声学参考消费者同步执行。
- 三个正式程序和期限宿主最终增量构建成功；生产禁链、核心源码、实际头依赖、独立测试链接和动态库守卫通过。
- 正式 Platform 的独立启动阶段探针通过：`python3 build/verification/third-party-reuse/platform-sigterm-probe.py`。
  以临时 FIFO 确认 `--check_config` 已进入配置读取后发送 SIGTERM，补入合法配置，正式进程返回 0。
  该证据只证明启动期间信号接纳，不补充运行中多拓扑排空验收。

静态与格式检查：

```bash
clang-tidy-18 -p build/release \
  --extra-arg=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 \
  --extra-arg=-Wno-unknown-warning-option \
  --header-filter='^/home/ss/workspace/dcp/src/' \
  src/platform/application/PlatformMain.cpp src/platform/projection/RuntimeDb.cpp \
  src/platform/task/TaskCoordinator.cpp src/plugins/framework/application/PluginProcessMain.cpp \
  src/transport/ExecutionCodec.cpp
```

五个自有生产实现 LLVM 18 tidy exit 0，保留命名/规模/声明参数名等提示，不声称全仓告警清零。
11 个修改的自有 C++ 源/头通过 `clang-format-18 --dry-run --Werror`；外部 fastaf 维护副本仅局部编辑，
不重排原有格式，其新逻辑通过正式 core 编译及回归。报告本地链接与 `git diff --check` 通过。

证据在 `build/verification/third-party-reuse/`：`consumers-final.log`、`gtest-final.log`、
`native-build.log`、`dependencies.log`、`platform-sigterm.log`、`platform-sigterm-probe.py`、
`format-files.txt`、`format.log`、`tidy.log`。早期候选阶段输出不作为最终源码通过证据。
本轮未运行 Sanitizer、独立 cgroup 的正式进程/多拓扑全套、ARM 实机、部署、安装包或发布。

## 2026-10-25：插件登记会话与历史身份回收

本轮将插件登记收敛为 BeginPluginRegistration → RegisterPlugin 两阶段；会话由 Platform 目录生成，
属于本次目录生命周期。待提交会话固定有效 10 秒、受并发数量和共享预算限制；有效期间同 attempt 重试不续期，
过期删除后可以重新 Begin，但旧票据不能复活。已存在的有效端点拒绝抢占；同会话同声明提交幂等，
不延长心跳租约、不重置尚未归还的信用。心跳、注销和调用故障摘除均核对准确 sessionId。

注销在同一目录同步边界内取消 pending 或删除 active，避免 Commit 穿过两次查找。
失租、注销与 Clear 删除完整登记和目录预算，不保留永久 UUID 墓碑或累计历史身份额度；
在途调用与既有不可变快照仍持有其实际尾部所需状态和预算。同 UUID 重新握手继承尚未归还的信用。
批量撤销先准备事件、退役信用和容器容量，再无分配提交，避免异常导致目录半删除而预算/通知丢失。

UUID v4 继续表示进程身份；本合同隔离旧会话，不永久禁止仍存活进程重新握手。
watchdog 保持进程监督，不参与登记授权。RPC 接入版本由 15 升至 16，Platform 与插件必须同步重编升级；
HTTP v4、Model ABI 和数据库格式不变。本轮不实现模型自动发现、公共模型 YAML 或动态端口分配。
已有默认声学数据目录整改保持。

实际验证命令：

```bash
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite platform --suite plugin_framework --suite contracts --suite transport --suite infra --suite model \
  -- -j4 --output-on-failure
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --regex '^(dcp_scripts_(build_delivery|deployment_control|package_install)|dcp_fast_acoustic_executor)_test$' \
  -- -j3 --output-on-failure
cmake --build build/release --target dcp_platform dcp_fast_acoustic_plugin dcp_model --parallel 4
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

- 最终消费者集合选择 96 个 CTest：76 个通过、20 个跳过，无失败，24.23 秒。
  跳过的是正式子进程及多拓扑系统测试：当前未提供独立的 DCP_TEST_CGROUP_ROOT，不计为通过。
- 交付/部署控制/安装事务脚本三组及 FastAcoustic 执行器一组均通过，27.71 秒。
  两个集合累计 **80 个独立 CTest 通过**。三个正式程序目标增量构建成功，目标禁链、核心源码、实际头依赖、
  独立测试链接和动态库守卫通过。
- 新回归覆盖一万次登记退出后的预算回零、4096 当前握手/登记容量回收、旧 pending 在新会话关闭后仍不可提交、
  丢响应幂等重试、同 UUID 信用继承、旧执行尾部不摘除新会话，以及 200 轮并发 Commit/Close 不遗留登记或预算。
  路由分桶、操作子集、负载/轮询、输入钳制、预留移动赋值与真实退出原行为同步验证。
- 真实 RPC/宿主回归覆盖正常 Close、相同端口复用、结果确认尾部和二十次实例换代。
  满载续租通过真实宿主线程及完整节点报告观察；不再用无票据心跳或第二客户端抢占宿主登记。
  初轮旧夹具失败已修正，最终集合 exit 0；早期失败日志不作为通过证据。

Sanitizer 使用专用 build/registration-asan，复用 release Conan toolchain 和离线依赖，
CMAKE_CXX_FLAGS 为 -fsanitize=address,undefined -fno-omit-frame-pointer，Release flags 为 -O1 -DNDEBUG -g1，
可执行与共享库链接均启用 address,undefined；第三方 Conan 依赖未重新插桩。

```bash
cmake --build build/registration-asan --target \
  dcp_plugin_registration_client_test dcp_plugin_registration_session_test dcp_plugin_host_lifecycle_test --parallel 2
cmake --build build/registration-asan --target \
  dcp_platform_execution_plugin_release_catalog_test dcp_platform_execution_plugin_directory_test \
  dcp_platform_execution_plugin_service_test --parallel 2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/registration-asan --parallel 2 --output-on-failure \
  -R '^dcp_plugin_(registration_client|registration_session|host_lifecycle)_test$'
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/registration-asan --parallel 2 --output-on-failure \
  -R '^dcp_platform_execution_plugin_(release_catalog|directory|service)_test$'
```

实际按客户端/宿主三组、目录/服务三组分别构建执行：**ASan/UBSan 6/6 通过**，无跳过和 Sanitizer 错误，
仅沿用既有 brpc 抑制，没有新增抑制。31 个本轮手写 C++ 文件通过 clang-format-18 --dry-run --Werror。
Catalog、Directory、Service、RegistrationRpc、RegistrationClient、RegistrationSession 六个实现通过 LLVM 18 tidy：
显式 --gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 匹配标准库，兼容 GCC 告警选项；
header-filter 锚定仓库手写 src，避免将生成 Proto 的 virtual 析构风格作为手写代码错误，未关闭项目 Werror。
仍有提示级风格/规模诊断，不表示全仓静态告警清零。git diff --check 通过。

证据位于 build/verification/registration-session/：full-consumers-final.log、delivery.log、native.log、dependencies.log、
asan-configure.log、asan-client-build.log、asan-client-tests.log、asan-core-build.log、asan-core-tests.log、
format-files.txt、format.log 和 tidy-handwritten.log。本轮未执行 TSan、ARM 实机、多机器实网或部署。

## 2026-10-24：默认声学运行数据目录精简

默认 acoustic 实例的缓存固定为 data/plugins/acoustic/cache/，输入快照位于同级 input_snapshots/。
实例身份和日志定位保持原合同，自定义声学与 Model 数据仍按原实例目录隔离。
部署安装事务兼容 plugins/acoustic/data/acoustic/ 与 data/plugins/acoustic/acoustic/ 两代旧布局，
仅移动 cache/、input_snapshots/；目标冲突或任一级目录为符号链接时拒绝，未知内容保留。
旧目录为空时移除，部分迁移或文件安装失败时逆序恢复原布局。

实际验证：

```bash
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release --suite plugin_framework --suite model \
  --regex '^dcp_(plugin_.*|model_.*|fast_acoustic_executor)_test$' -- -j4 --output-on-failure
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_(build_delivery|deployment_control)_test$' -- -j2 --output-on-failure
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_(package_install|deployment_control)_test$' -- -j2 --output-on-failure
cmake --build build/release --target dcp_fast_acoustic_plugin --parallel 4
```

插件框架与 Model 的 18 组、构建交付/部署控制/安装事务脚本的 3 组共 21 组独立 CTest 通过；
默认路径回归同时核对缓存、快照根、实例身份及 Model 路径。RuntimeLayoutMigrationTest 的 10 项专测通过，
覆盖两代迁移、重复执行、未知内容和其他实例、活跃进程拒绝、冲突、各级链接及迁移/安装失败回滚。
三个修改的手写 C++ 文件通过 LLVM 18 格式检查，四个 Python 文件通过 AST 语法检查，git diff --check 通过。
正式声学程序已增量构建；本轮未执行真实安装包和正式子进程拓扑验收，未部署、未迁移 /opt/dcp 数据。
证据位于 build/verification/acoustic-data-layout/。

## 2026-10-24：同步最终结果直接交接与任务状态收口

当前计算接口保持一次同步响应：完整结果在声明长度校验后先取得统一内存预算，收齐并核对编码、
实际发布和实例回执后原子提交成功，原正文与同一份预算直接移交 HTTP IOBuf，真实发送尾部释放。
最终结果不再创建文件或 SQLite 留存索引，删除结果写盘线程、结果 TTL、Publishing 和 JobFailureStage；
错误正文不再包含 stage，错误码、关联 ID、诊断和执行事实保留。结果运维字段为 result_delivery。
通用 FileStore 持久模式回归归回 test/infra/storage，不删除历史部署数据或迁移能力。

实际验证命令及结果：

```bash
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite platform --suite infra --suite transport --suite plugin_framework --suite model \
  -- -j4 --output-on-failure
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release --suite contracts -- -j4 --output-on-failure
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --regex '^(dcp_platform_job_(registry|service|values)|dcp_fast_acoustic_executor)_test$' \
  -- -j4 --output-on-failure
cmake --build build/release --target dcp_platform dcp_fast_acoustic_plugin dcp_model --parallel 4
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

- 消费者集合选中 93 个 CTest：73 个通过、20 个跳过，无失败；跳过原因是没有提供独立的
  DCP_TEST_CGROUP_ROOT，未执行正式子进程与多拓扑系统验收，不将跳过计为通过。
- 独立 contracts 三组、FastAcoustic 执行器一组通过；最后两个 Job 实现去除冗余复制后，
  Registry、Service、值状态三组复验通过。独立通过的 CTest 合计 77 个。
- 回归覆盖真实 RPC 两跳、原始正文与标准 Content-Length、超过 4 MiB 的结果、已有预算直接移交、
  慢客户端断连与 Stop/Join、零长度、预算不足、回调异常、取消/超时及同名代次隔离。
  PlatformApp 的真实 HTTP 回归证明不创建 data/results，且旧路径被普通文件占用仍能计算。
- 39 个修改/新增手写 C++ 文件通过 LLVM 18 格式检查；三个修改的 Python 系统测试通过 AST 语法检查；
  git diff --check 与实际目标、头依赖、独立核心链接守卫通过。
- Payload、JobRegistry、JobService、JobTable、HttpGateway、HttpServer 六个实现通过指定 TU 的 LLVM 18 tidy；
  最后修改的 Registry/Service 已复验。仍有命名、函数规模和默认成员初始化等提示，不视为全仓静态诊断清零。
  本次未执行 Sanitizer、断电、部署或全量安装包进程验收。

证据位于 build/verification/synchronous-result/：consumers.log、job-and-acoustic.log、contracts.log、
format-files.json、format.log、tidy.log、tidy-last.log、dependencies.log。

## 2026-10-24：端点、PID 与 YAML 查询边界修复

基线为 `2e70eda9`。本轮只补三项仍缺失的实际缺陷，不整合旧整改分支：
固定/发布端点在进入 C 接口前拒绝嵌入的 NUL；`ProcessRecord` 只接纳 JSON 正整数 PID；
`YamlReader` 的缺失路径查询不再插入节点。合法端点、进程准确身份、显式 null、默认值及类型错误语义保持。
实现与接口/模块说明同步，没有增加依赖、运行状态或协议字段。

新增回归先于实现运行：正式基础测试的 YAML、端点两个目标均因新增断言失败；
PID 精确回归出现四个类型接纳失败和两个非有限数转换错误，随后修复转绿。
PID 回归包含 13 种非法值，并验证进程查询、信号及原记录保持；配置与广告解码另有真实消费者负例。

本轮实际验证命令：

```bash
DCP_BUILD_JOBS=2 python3 scripts/run_tests.py release \
  --regex '^(dcp_infra_(yaml_reader|endpoint|log_config)|dcp_transport_execution_codec|dcp_plugin_(process_options|registration_client|instance_setup)|dcp_platform_application_config(_command)?|dcp_platform_node_control_(rpc|client))_test$' \
  -- --parallel 1
python3 scripts/run_tests.py release \
  --regex '^dcp_scripts_(start_stop|watchdog|package_install|dcpctl_status)_test$' \
  -- --output-on-failure
```

| 验证范围 | 结果与证据 |
|---|---|
| 正式基础与 C++ 消费者构建/测试 | **11/11**，无失败或跳过，CTest 3.14 秒；`consumers-release.log` |
| 正式部署脚本消费者 | **4/4**，41.29 秒；本轮工具回执，覆盖 start_stop、watchdog、package_install、dcpctl_status |
| 格式调整后的端点目标复验 | **1/1**；`endpoint-final.log` |
| LLVM 18 格式、八个修改 C++ 文件 | 通过；`format-final.log`。初次端点测试续行格式提示已按 clang-format 修正 |
| 六个修改编译单元静态检查 | 退出 0，无阻断；既有提示级诊断保留，未降低规则；完整命令与输出见 `tidy.log` |
| 两个 Python 文件 AST 与限定差异空白 | 通过；未改其他 Python 模块 |

日志目录为 `build/verification/three-input-fixes-20261024/`，`regression-before.log` 保留新增基础回归的原始失败。
未执行 Debug 全套、全仓测试、Sanitizer、ARM 或跨机实网；本轮修改不涉及执行生命周期或协议格式。
未提交、部署或发布，保留用户原有未跟踪审查文档。

## 2026-10-23：全仓再次审查与最终复用整改

本阶段在当前主工作区补审全部 219 项生产 C++/头/Proto，连同测试、构建、配置及原核接入边界，
546 项清单均有逐文件审查记录；560 条阅读记录已校验现行 SHA。新增 C01～C23 的问题、复用接口、
完整行为和保留理由见[全仓再次审查](remediation/third-party-reuse-2026-10-23.md#全仓再次审查逐文件补盲与完整行为复核)。
用户确认保留现行 4 MiB 策略，已修正 AGENTS.md 旧上限说明，没有改变接纳范围。

| 本阶段实际验收 | 结果 |
|---|---|
| 主区正式 Release 生产构建、真实独占 cgroup、正式入口全部 122 项 | 构建成功；单次 **119 通过/3 脚本超时/0 目标跳过**，681.27 秒；保留原全套失败结果 |
| 三脚本原超时/原断言下专项复验 | **3/3 通过**，37.01/29.19/23.05 秒，共89.26秒；不将资源竞争推测写成已证实根因 |
| 最后接口/辅助变化后的七模块104项消费者 | **103 通过/1 测试同步失败**；C23 明确启动通知与回调返回后扣账时序，修正后完整 JobExecutor 14 用例连续 **50 轮通过**；生产未改 |
| ASan/UBSan/LSan：原核核心/构造分配失败/声学执行器，以及TaskStream/direct/ChildCalls | 两组分别 **3/3**，66.70秒及11.11秒；只复用既有精确 brpc 抑制 |
| 全仓 format、49 Python AST、17 Shell语法、差异空白、真实 Release 依赖守卫 | 通过；不把选定 TU tidy 通过当作全仓静态检查清零 |
| 最终新增回归/辅助静态复验 | 三组共11个完整TU通过，含ChildCalls、TaskStream、JobExecutor及HttpClient；提示级诊断保留，无新增抑制 |
| 角色配置、真实 CTest 属性、Compose 及容器资源启动器 | control/execution `--check_config`成功，HTTP测试 TIMEOUT=90生效；Compose配置及独占cgroup真实探针通过，未构建正式业务镜像 |

证据目录为 `build/verification/reuse-full-audit-20261023/`，完整命令、失败日志和版本差异见上述记录。
前阶段依赖守卫失败与缺少真实进程环境的跳过不能作为本阶段结论；当前守卫已通过，真实进程场景实际运行。
同时更正前阶段跨PowerShell shell循环可能空跑造成的主区全量一致性声明：快照内SHA和测试仍有效，
本阶段改为实际Python枚举/逐文件比对，不据空循环宣布一致。
未跑完整Debug、全仓tidy、ARM、Python3.10实机、真实断电、Postman桌面、正式Docker业务镜像或托管CI；
端口释放后竞争窗口和跨Store全盘配额仍按独立问题记录。未提交、部署或发布。

## 2026-10-23：execution 活动许可与目录实现整改

本轮在已有工作区改动上完成 execution 审查发现的五项整改：准确实例失效后撤销尚未授予的活动等待，
登记结果与移除通知改为窄身份，在线广告快照按实际在线内容预留，活动调度只扫描等待索引，
准确活动上限一次加锁读取；同时移除 execution 未使用的 JSON 依赖。RPC v13 和真实执行/通信尾部释放合同保持。
现行行为见 [模块 README](../src/platform/execution/README.md) 和 [架构](architecture.md)。

活动授予在锁外采样控制代次和候选资格，重锁后复核准确票号、等待状态与两层额度；
按账本 -> 目录的单向锁序再次核对准确实例，并在目录查询返回后重新检查任务期限，再提交活动额度。
已取得的额度仍须准确 Release 或真实 Drained 才能归还；换代、取消和失联不证明执行已退出。
登记返回值/移除事件不再持有完整广告副本，冻结目录与旧调用尾部的预算继续保留；
在线快照估算和复制使用同一目录锁及时间点，空在线目录不再次预留全部冻结广告。

新增 9 个正式回归，覆盖换代/撤销/控制变更的等待申请、最终提交前失租、目录等待期间到期、
调度快照期间释放并取得下一序号，以及窄身份返回、空目录预算和活动上限准确身份读取。
活动夹具关闭无关后台观察，用闸门和受控时钟确定竞争顺序；测试中的可选值缺失采用显式致命失败分支。

以下首轮验证在包含其他既有改动的组合工作区执行；隔离候选补验单独列出。

| 实际验证 | 最终结果与证据 |
|---|---|
| `cmake --build build/release --parallel 2 --target ... dcp_platform`，完整 17 消费者目标列表保存在日志首行 | 正式程序及 17 目标构建通过；`build/verification/execution-remediation-20261023/consumer-build-final.log` |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py release --xml --regex '^(dcp_platform_(execution_.*\|application_combined_lifecycle\|task_coordinator\|node_session)\|dcp_plugin_(runtime\|runtime_rpc)\|dcp_contracts_plugin_contract)_test$' -- --parallel 1` | **17/17**，28.65 秒，无失败或跳过；`consumers-release-final.log`。之后只有目录测试显式缺失分支调整，正式入口精确复验目录 **1/1**；`directory-release-final.log` |
| `build/release/test/platform/dcp_platform_execution_service_test --gtest_filter=ActivityPermitTest.* --gtest_repeat=30` | 每轮 14 用例，连续 **30/30**，共 420 次通过；`activity-repeat-final.log` |
| 既有 `build/payload-asan` 中重建 service、plugin_directory、plugin_release_catalog 三目标，再运行 `ctest --test-dir build/payload-asan --output-on-failure --parallel 1 -R '^dcp_platform_execution_(service\|plugin_directory\|plugin_release_catalog)_test$'` | ASan/UBSan **3/3**，25.58 秒；开启 `ASAN_OPTIONS=detect_leaks=1`，沿用 `test/sanitizers/BrpcLeak.supp`；`asan-build-final.log`、`asan-tests-final.log`。目录测试最后调整后重编并精确复验 **1/1**；`directory-asan-build-final.log`、`directory-asan-tests-final.log` |
| `python3 scripts/verify.py format`，显式 12 文件，清单为 `sources.json` | LLVM 18 通过；`format-last.log` |
| `python3 scripts/verify.py tidy --mode release`，首轮所选 7 单元及最终受影响单元复查 | 所有阻断诊断已关闭；NodeExecutionService/其测试最终复查、目录测试最终复查分别退出 0；`tidy-final.log`、`tidy-directory-final.log`。其他单元在完整巡检中无阻断；保留函数大小/复杂度等提示，不机械拆分 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、核心源码、实际头依赖、独立测试链接及动态库检查通过；`dependencies-final.log` |
| `git diff --check --` 本轮涉及路径 | 通过；只核对限定差异，不回退用户已有修改 |

证据统一位于 `build/verification/execution-remediation-20261023/`，包含起始文件快照、
本轮限定差异 `own-changes.patch`、最终源码摘要及完整命令/输出；各阶段初次失败日志均保留。
并行消费者复验曾出现 60 ms 测试租约下无可用插件、测试程序临时权限拒绝，依赖目标图生成也曾 120 秒超时；
没有调整生产期限或放宽断言，编译完成后单并行复验 17/17 和依赖检查均通过。
首轮静态检查还包含编辑期间不完整头文件及可选值访问诊断，源码稳定后修正并复查，未降低检查规则。
未执行全仓完整套件、Debug 全套、TSan、ARM 实机或大规模吞吐/峰值压测；不将算法复杂度改善当作已测性能指标。
上述组合验证完成时尚未提交、部署或发布。随后完成以下隔离候选补验与提交核对。

### 隔离提交候选补验

经用户确认，提交范围为本轮整改及最小必要前置依赖。候选以
`26518bf231811a2ee1e4a7ff7e1ac7ea9de92040` 为基准，抽取 22 个文件的选定内容，
包括目录预算所需的 `MemoryBudget`、纯值内存估算、构建登记和回归；
`PluginService::InstanceAdvertisements` 保持既有 vector 端口，目录独立提供带预算的共享快照。
独立源码位于证据目录的 `commit-scope/source/`，复用现有 Conan 依赖工具链，单独配置 `commit-scope/release/`。

| 隔离候选实际验证 | 结果与证据（相对 `commit-scope/`） |
|---|---|
| `cmake -S source -B release -G Ninja ...`；`cmake --build release --parallel 2 --target ...`，完整参数见 `commands.json` | 配置、正式 Platform 与 18 个消费者构建通过；`configure.log`、`build.log`、`build-final.log` |
| `ctest --test-dir release --output-on-failure --no-tests=error --parallel 1 -R ...`，选择式见 `commands.json` | **18/18**，28.03 秒，无跳过；`tests.log` |
| `release/test/platform/dcp_platform_execution_service_test --gtest_filter=ActivityPermitTest.* --gtest_repeat=10` | 每轮 14 用例，**10/10**，共 140 次通过；`activity-repeat.log` |
| 显式 15 个手写文件的 `clang-format-18 --dry-run --Werror` | 通过；`format.log` |
| 独立源码的 `python3 scripts/verify.py tidy --mode release`，显式全部 9 个候选实现/测试单元 | 退出 0，无阻断，提示级诊断保留；`tidy-candidate.log` |
| 独立源码的 `python3 scripts/ci/check-target-dependencies.py --build-dir .../commit-scope/release` | 补齐守卫要求的插件与核心测试产物后通过；`dependency-build.log`、`dependencies-candidate-final.log`；首次产物缺失失败保留在 `dependencies-candidate.log` |
| 独立暂存索引的 `git diff --cached --check` | 通过；隔离候选差异相对上述基准保存在 `candidate-final.patch` |

本次隔离补验未重跑 Sanitizer、全仓完整套件或 ARM 实机；上方组合工作区的 ASan/UBSan 结果保持其原覆盖边界。

验证期间共享仓库新增提交 `a8bcd752cdf88fe0642aa87e9de3cc5d03e257e8`，已包含本轮整改代码及前置依赖。
核对原组合工作区的 13 项源码摘要后，差异仅为补齐标准头与显式目标依赖，均已通过上述独立构建；
最终仅追加预算条件说明和本验证记录，保留该提交中的组合实现。隔离候选与最终组合提交的接口范围分别如上，
不将两棵源码树的验证结果混为同一次全仓验收。


## 2026-10-23：内存整改的库复用与配置边界补审

本次集中审查参数/结果/内存整改新增代码：直接使用 SQLite 标准 RAII，删除重复身份判断及会话堆包装，
冻结启动端口和资源策略，Model 分离包 inspect 与启动 describe_config。H/M/W 不进入逐次任务消息；
现有 HTTP/Stream 原生接口继续复用，跨组件内存准入和持久 UTC 留存仍由 DCP 维护。
具体发现、保留理由、启动/逐次归属表及源代码证据见
[整改记录的追加审查](remediation/payload-memory-retention-2026-10-23.md#追加审查既有库复用与启动配置归属)。
本次基线和证据为 `build/verification/payload-reuse-config-20261023/`，以下结果不覆盖或改写先前历史记录。

| 本次实际验证 | 结果与边界 |
|---|---|
| 官方 `build.sh debug` / `release` | 最终均退出 0；`build-debug-final.log`、`build-release-final.log`。共享脚本编辑中间态及同目录构建调度冲突的初次失败保留 |
| Release 官方七个 C++ 套件、真实独占 cgroup | **103/103**，91.45 秒，无跳过；`tests-release.log` |
| Debug 官方相同七套件、真实独占 cgroup | **103/104**，148.91 秒；包含期间并行新增的声学分配回归。唯一失败是 Relay 实例失配握手的业务拒绝被 E1003 流错误覆盖；`tests-debug-complete.log`。本轮内存/配置、Model、修正后的投影测试均通过，不将总结果写成通过 |
| 上述 Relay 子用例独立重复 | **20/20**，真实 cgroup；`handshake-repeat.log`。未修改协议实现或断言，不凭独立重复通过关闭全套中的失败 |
| GCC ASan/UBSan 与 leak 检查 | **13/13**，26.15 秒；增加 JobRegistry/Table，保留原正文/子调用/存储/HTTP/Stream/声学覆盖；`asan-build.log`、`asan-selection.json`、`asan-tests.log`。只复用既有精确 brpc suppression |
| Release fresh 组件包官方测试 | **1/1**，184.88 秒；`component-packages.log`。完成真实临时安装、Model 导入、三拓扑、组件事务和卸载；未放宽显示断言、未用诊断副本替代 |
| 受影响脚本官方八项选择 | **6/8**；`tests-scripts.log`。watchdog 的短时序断言失败和 build_delivery 的 90 秒超时保留 |
| 上述两个原脚本分别复验 | watchdog **49/49**，25.646 秒；build_delivery **32/32**，198.260 秒，均退出 0；`review-retention/{watchdog,build-delivery}-isolated.log`。未改源、断言或时限；原 CTest 超时仍未解决，未据此把八项总结果改报成功 |
| 完整 TU 静态分析 | 十个生产单元、六个测试单元无剩余阻断；记录见整改文档。初次 JobTable/E2E optional 阻断用明确缺失分支修正，保留全部业务断言，无新增抑制 |
| 组合区格式、语法与实际依赖守卫 | 交付检查 162 个 C++、25 个 Python AST、4 个 shell 通过；`format-syntax-delivery.log`、`quality-selection.json`。Debug/Release 目标、头和链接守卫均通过；`dependencies-*.log`，不把并行新增代码全部归为本次实现 |

真实 cgroup 的 18 个资源专项、开发入口 9 项和先前构建接线 31 项也在工具回执中通过；这些回执没有
补造 stdout 日志，不以旧日志替代。正式进程、组件包及专项测试均使用临时目录和独占委派子树；
没有修改宿主安装、部署、发布或提交。握手生命周期与临时 CMake 负例配置耗时作为独立剩余问题记录，
不扩大本次内存/配置整改到协议完成权或构建性能重构。

## 2026-10-23：参数热度、进程预算与持久结果

本轮组合工作区落实一进程一份 M、启动前 cgroup v2 硬上限 H、作者显式消费原文与声学阶段收缩，
以及独立 SQLite 留存索引和原 UTC 到期清理。HTTP v4、内部 v13、Model ABI 保持。
问题、最终所有权、配置升级、故障边界及完整命令见
[整改记录](remediation/payload-memory-retention-2026-10-23.md)。证据目录为
`build/verification/payload-memory-retention-20261023/`，最初差异保存在其中 baseline.patch。
保留并行 contracts 和第三方复用改动，不将工作区全部差异归为本轮新增。

| 最终验证 | 实际结果与证据 |
|---|---|
| 官方 `build.sh debug` / `release`；官方七个 C++ 套件 | 生产构建通过；包含所有最终修复的 Debug **103/103，101.20 秒**，Release **103/103，95.46 秒**，无跳过；`tests-cpp-last-debug.log`、`tests-cpp-last-release.log` |
| 真实委派 cgroup 与正式进程 | 全套通过真实 UUID 委派子树以 ss 执行；边界专项 **14/14**，含启动前 PID/归属、verify、祖先限制、派生进程、真实 OOM/有限重启及看门狗存活；`../payload-memory-retention/cgroup/real-cgroup.log` |
| GCC address/undefined、leak 检查 | 精确构建并运行 **11/11**，16.07 秒；覆盖内存账、载荷、Runtime/子调用、快照、FileStore/JobExecutor、HTTP、Stream/direct delivery 和正式声学执行器；`asan-selection.json`、`asan-tests-last.log`。仅复用既有精确 brpc leak suppression |
| 官方 scripts 全套 | **16/18**；失败为原有状态输出的四个“（本机）”断言，以及组件包末尾同一断言；HEAD 原模块/测试可重现，未放宽官方测试；`tests-scripts-final.log`、`../payload-memory-retention/cgroup/baseline-dcpctl-output.log` |
| 冻结后的 fresh 组件包 | 完成声学三拓扑、HTTP41、多节点取消恢复、Model 导入和角色切换，仍仅由上述基线断言阻断；`component-packages-last.log`，官方结果不能记为通过 |
| 组件包受阻后的尾部补验 | 同一包的独立忽略副本仅将已证实的单条 HEAD 断言记为告警，其余断言保留；多 Model 显示、卸载保留、复装 purge 与外链边界通过，不计入官方成功数；`component-packages-tail-supplement.log`、`component-tail-diagnostic.diff` |
| 小负载四并发 HTTP 内存采样 | combined/control_execution/multi_node 均满足 Platform M 当前≤峰值≤上限，各实例 cgroup 无 OOM kill；`concurrent-memory-release.json`。不是满容量压测，也不声称插件 M 与 kernel 指标相等 |
| 当前改动文件格式/语法 | 146 个 C++、24 个 Python AST 和 2 个 shell 通过；`quality-selection.json`、`format-delivery.log` |
| 生产静态检查 | 11 个实现单元，加最后变化的 FileStore/ResultPolicy/Runtime/Context/FA 复验通过；`tidy.log`、`tidy-last.log`；提示级复杂度、拥有参数和旧命名保留，无新增抑制 |
| 七个关键回归单元静态检查 | 首轮在五个单元出现 62 项阻断；明确 optional 缺失分支后，五个修改 TU 完整复验通过；另两个无阻断且未改动。`tidy-tests.log`、`tidy-test-*-final.log`、`tidy-job-executor-test-final.log`；两个移后接口测试与分配故障注入的三个精确单行例外有原因说明，不关闭整文件/生产规则 |
| 静态修正后的五个测试消费者 | 保留全部断言并重新构建；Debug、Release、ASan 各 **5/5**；`tests-static-complete-{debug,release,asan}.log`。此后未改生产源码，不把旧失败日志改写为成功 |
| 两配置实际目标/头/链接守卫；守卫回归 | Debug/Release 均通过，包含新 memory 技术基础目标，**44/44**；`dependencies-complete-debug.log`、`dependencies-complete-release.log`、`target-dependencies-regressions-last.log` |

早先第三方复用独立快照中“依赖检查未通过”的记录保留其当时边界；本轮已同步存储私有 SQLite、
作者 API 的有状态职责及正式 verify 入口公开头归属，并通过上述两配置实际守卫，没有给值目标开放资源实现。
持久回归包括正常重启、文件/索引/待删提交边界 SIGKILL、unlink 后索引删除失败与恢复、
活跃读取和删除失败保额；未做真实断电、介质/fsync 故障、systemd PID 1 容器或 ARM 实机验收。
同文件系统跨 Store 的磁盘硬边界仍是后续独立问题。未部署、发布或自动提交。

## 2026-10-23：业务路径补审与遗漏整改

首轮八类机制整改不足以证明业务实现已充分审查。继续补审并落实 B01～B16：节点票号回滚/操作选择/
分块报告、任务流正文直接借用/分块接收/UTF-8 截断、等待期限、Job 终态、预留边界与统一响应编码，
以及插件发布比较/失败摘要/停止查询/摘要、载荷物化和内存正文直接发布。具体问题、保留行为及源码依据见
[补审与整改记录](remediation/third-party-reuse-2026-10-23.md#业务路径补审与遗漏整改)。

| 本阶段实际验证 | 结果与边界 |
|---|---|
| 独立快照正式 `build.sh release`，最终正式 `run_tests.py release` 七套件 | 185 步生产构建及最终 34 步相关增量编译成功；103 个 CTest 目标中 **80 个通过、23 个跳过、0 个失败**，40.17 秒。缺少受限进程测试环境的场景没有计为通过。 |
| 19 个生产单元 tidy 巡检；FileStore/ChildCallSession 修正后完整复查 | 初次两项阻断已复查关闭；提示级诊断保留。FastAcoustic 含两个编译消费者。 |
| 9 个回归单元 tidy 巡检；PayloadTest/TaskCoordinatorTest 修正后完整复查 | 初次 14 项阻断已复查关闭；包括有意验证消费失败保留及接收器移后拒绝行为的精确行级解释。 |
| 首轮 HTTP/RuntimeDb 两项维护问题的完整 tidy 复查 | 通过；显式致命失败分支、移除未使用捕获，及单行非法枚举故障注入说明。 |
| 显式 48 个手写 C++ 文件格式；49 项源码摘要；限定差异检查 | 通过；生产清单各文件交付前均与主区逐字节一致。清单包含并行任务已完成的测试适配，不全部归为本轮新增修改。 |
| 实际目标依赖与头职责检查 | **未通过**：存储新增 SQLite 依赖、插件 API 归属及 Model 私有头依赖尚未满足当前职责规则，须由对应并行整改核对。没有放宽规则或沿用首轮通过结果。 |

证据为 `build/verification/third-party-reuse-20261023/followup/`。初次组合的 14 个失败/23 个跳过、
中间编译与静态失败日志全部保留。同步当前已完成的夹具、内存合同和配置校验顺序后才重跑；没有回退主区
并行改动。完整命令、日志映射和不适用的替换见上述记录。未重跑 Debug 全套、脚本全套、Sanitizer、ARM 实机，
未提交、部署或发布。当前代码复用漏项已整改，整库验收仍受依赖检查及受限进程场景未覆盖两项限制。

## 2026-10-23：首轮逐模块既有库复用审查

按本轮起始模块边界审查并完成八类整改：stduuid 随机生成、Channel 固定配置继承、brpc 原生完成回调、
IOBuf/protobuf 控制帧直接编解码、SQLite 语句复用、BTL1 原生端序转换、Job 接纳作用域回滚和 HTTP ASCII 转换。
未新增依赖、协议或数值公式；逐模块保留理由、源码依据及精确命令见
[本轮审查与整改记录](remediation/third-party-reuse-2026-10-23.md)。

| 当前实际验证 | 结果 |
|---|---|
| 正式 `build.sh debug` 与七个 C++ 套件 | 生产构建通过，102/102，CTest 112.85 秒；在并行内存整改扩展前完成 |
| 独立源码快照的正式 `build.sh release` 与相同七套件 | 生产构建通过，102/102，CTest 104.17 秒 |
| 快照显式 17 文件 format；11 个生产及 3 个测试单元 tidy | 通过；提示级诊断保留，不代表其他文件全量静态检查通过 |
| 快照实际头依赖、独立测试链接、动态库与生产禁链检查 | 通过；含 FastAcoustic 正式源码测试消费者新增的显式 brpc 依赖 |
| 快照 18 项源码/构建摘要与本轮限定差异检查 | 通过 |

证据目录为 `build/verification/third-party-reuse-20261023/`。最终 Release 快照基于
`26518bf231811a2ee1e4a7ff7e1ac7ea9de92040 + reviewed-source.patch`，没有纳入同时进行的载荷内存保留整改。
共享工作区的该项整改曾造成 CMake 职责未登记和静态读取中间状态；没有覆盖其文件，也没有把快照通过
当作 MemoryLease/Payload/插件请求新接口组合已通过。JobService/FastAcoustic 上的本轮复用代码仍保留。

首轮控制帧编译失败、ASCII 命名空间修正、共享区配置阻断与静态失败日志均保留。HTTP 测试的 optional
断言识别/未使用捕获和投影测试的非法枚举注入仍有既有静态阻断，两个测试文件未计为 tidy 通过；
对应运行消费者当时已通过。这两项静态维护问题在上述业务补审中已关闭；此处保留首轮证据边界。
未执行脚本全套、Sanitizer、ARM 实机、提交、部署或发布。

## 2026-10-22：brpc 既有能力复用审查

审查当前固定的 brpc 1.18.0 及本地 recipe 补丁源码，按现有合同保留等价行为：

| 能力 | 审查与整改 |
|---|---|
| 单条消息 4 MiB、连接空闲超时 | 已使用 max_body_size、idle_timeout_sec 配置，没有另写传输解析器或空闲计时器。 |
| 单次 RPC 超时与禁重试 | 删除 Controller 重复设置，统一继承 ChannelOptions；整份报告跨多个 RPC 的剩余期限仍由 DCP 收紧。依据 channel.cpp::CallMethod 的默认值继承及每次调用重新计时。 |
| 提交后额度释放 | 复用 butil::MakeScopeGuard，移除 ownsCommit 及成功/异常分支的手动重复清理；先销毁完整报告，再归还额度。 |
| 断连回调生命周期 | 在使用点直接用 brpc::NewCallback 替代 ReceiveCancelled Closure，不增加转发函数；保留 weak_ptr，不额外延长接收状态或预算寿命。 |
| HTTP 分帧完整性 | 信任 http_parser.cpp、HttpMessage::OnMessageComplete 和错误结束通知，删除接收过程和结束时的重复声明长度检查及重复结束状态；头阶段长度转换仍供容量预留使用。 |
| 渐进输入累计上限与总预算 | 保留；HttpMessage::OnBody 的渐进分支不检查全局 max_body_size，框架并发或 socket 未写字节限制也不覆盖应用持有的跨连接输入/结果。 |
| 绝对期限及目录原子提交 | 保留；单次 RPC 超时和 Stream 空闲超时均不覆盖整份报告；框架不了解完整目录事务、实例换代、提交确认和提交尾部配额。 |

Stream 能提供按序消息及传输窗口，但消息交给回调后窗口可归还，已解码的目录仍存活；
改用 Stream 仍需多条消息、完整性/提交协议、接收对象和关闭生命周期，不能通过配置消除这些业务规则。
HTTP 继续使用原生 ProgressiveReader；set_progressive_read_timeout_ms 只约束客户端渐进响应的空闲间隔，
不能替代从请求头起算的绝对接收期限。Server/Method 并发额度不能替代头阶段业务分组及共享字节预算。

本轮仅简化三处手写实现，不新增转发层、包装类型或依赖；既有协议及资源边界不变。
实际验证命令：

```bash
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '^(dcp_platform_node_control_rpc_test|dcp_platform_node_control_client_test)$' --xml -- --parallel 2
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '^dcp_platform_api_server_test$' --xml -- --parallel 1
cmake --build build/release --target dcp_platform --parallel 3
python3 scripts/verify.py format src/platform/api/HttpServer.cpp src/platform/node/NodeControlClient.cpp src/platform/node/NodeControlRpc.cpp
python3 scripts/verify.py tidy --mode release src/platform/api/HttpServer.cpp src/platform/node/NodeControlClient.cpp src/platform/node/NodeControlRpc.cpp
```

三个目标 **3/3** 通过，共 **72** 个 GTest 用例，无失败或跳过；节点控制测试耗时 2.50 秒，HTTP 测试耗时 12.03 秒。
覆盖大目录分块/完整提交、提交尾部名额、整份报告期限，以及 HTTP 声明长度/chunked 完整性、截断、超限、断连和停止。
正式 dcp_platform 增量构建、三个手写文件的 LLVM 18 格式检查通过。
tidy 退出 0；HTTP Dispatch 的既有大小提示及 NodeTypes.h 三项既有冗余初始化提示仍保留，
未为消除函数大小指标机械拆分；NewCallback 的形参必须按值绑定，对该参数注明精确的检查例外。
日志在 `build/verification/brpc-reuse-audit/`，GTest XML 在 `test_reports/release/`。
本轮未重跑完整套件、Sanitizer、打包或部署；上一轮完整验证记录仍见下一节。

## 2026-10-22：插件目录分块提交与统一 4 MiB 框架消息上限

目标已完成：远端插件目录通过 `ReportPluginsChunk` 顺序分块，收齐并校验后一次替换目录；
Platform 与插件进程共用 `kMaxRpcMessageBodyBytes`，启动时精确设置为 4 MiB。
本轮保留北向 HTTP 渐进接收及其 4 MiB 累计检查、头阶段准入、共享预算和接收绝对期限。
计算正文和结果仍沿用既有 1 MiB Stream 消息；不涉及热数据调度、结果跨重启留存或安装部署。

实际命令：

```bash
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic --xml -- --parallel 3
python3 scripts/run_tests.py release --suite scripts --regex '^dcp_scripts_(proto_generation|target_dependencies|run_tests_suites)_test$' -- --parallel 2
cmake --build build/release --target dcp_platform dcp_model dcp_fast_acoustic_plugin --parallel 3
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
python3 scripts/verify.py tidy --mode release src/platform/node/NodeControlRpc.cpp src/platform/node/NodeControlClient.cpp
```

六个相关套件 **92/92** 目标通过，CTest 总耗时 79.34 秒；三个脚本合同 **3/3** 通过。
覆盖 combined、control/execution、多节点、登记重连、根/子调用、取消、停止与正式 Model/声学插件进程。
生产三个目标构建通过，实际生产禁链、头依赖、独立测试链接与动态库检查通过。
21 个修改的手写 C++ 文件通过 LLVM 18 格式检查，选择清单位于 `build/verification/rpc-report-chunks/format-files.json`。
两处报告实现的 tidy 退出 0；保留完整接收/提交状态迁移的一项函数大小提示（104 条语句），
以及 `NodeTypes.h` 三项既有冗余初始化提示，未为消除指标机械拆分状态规则。`git diff --check` 通过。

| 行为 | 验证证据 |
|---|---|
| 大目录分块 | 全局 4 MiB 条件下，真实 NodeControlClient/Rpc 上报 512 实例、每实例 64 个长名称操作，完整编码总量超过 4 MiB；独立块不超过 1 MiB，最终目录完整，随后空报告可清空。 |
| 完整提交与信用 | 4096 实例按块接纳；末块前原目录不变；重复、缺块、错序、声明不符及冲突报告不提交，原有预留保持；完整成功才返回 committed。 |
| 接收与提交配额 | 每端点最多一份、总共四份、累计编码字节最多 512 MiB；阻塞目录通知期间仍占名额，失租清理不能提前释放提交中的额度，正文释放后才归还。该编码字节预算不是 RSS 上限。 |
| 期限与恢复 | 首块起固定 15 秒，后续块不延长；客户端每块延迟小于 rpcTimeout、累计超过整份期限时仍失败，不发送完成块。准确实例换代、旧报告、心跳失租及既有退避恢复均覆盖。 |
| HTTP 重评 | 全局 4 MiB 下，未完成接收先占额度、已知长度预留、低速上传绝对超时及正好 4 MiB/超出一字节仍正确；渐进响应客户端在复用/短连接模式均完整接收 5 MiB 结果。 |

HTTP 保留的依据：brpc 1.18 普通模式完整收包后才交付服务，并发准入也发生在此之后，不能替代
完整缓冲前的共享预算；持续读写会刷新 idle，不能替代固定接收期限。渐进分支绕过普通路径的
max_body_size 累计检查，所以 DCP 的整个正文累计检查仍不可删除。配置为 4 MiB 的 brpc 普通客户端
会拒收更大的响应，应使用渐进响应及独立结果限额；其他 HTTP 客户端不受 DCP 进程内 gflags 约束。

兼容性：旧全量 `ReportPlugins` wire 方法已退出，新旧控制/执行节点必须同步升级，混用明确失败，
不会把一个块当成完整目录。本地 combined 的值端口继续调用同一个完整目录接纳规则。

证据位于 `build/verification/rpc-report-chunks/`：`release-suites.log`、`http-tests.log`、
`node-tests-recheck.log`、`tidy.log`；GTest XML 位于 `test_reports/release/`。
首次定向构建曾因新增头职责登记及 RPC 测试缺少客户端链接而失败，补齐 CMake 后重编、复验通过；
失败日志 `node-tests.log` 不作为通过证据。未运行 Debug、Sanitizer、完整打包或安装部署。

## 2026-10-22：北向输入硬上限 4 MiB 与内部消息大小核对

北向 HTTP 正文与正式装配的根输入上限统一为 4 MiB（4,194,304 字节）；
直接构造 HTTP/Platform 选项也不能放大上限。非计算入口仍只接收空正文，内部执行输入与结果额度分别维护。
本轮保留现有渐进读取、共享字节预算和绝对接收期限，不修改全局 `max_body_size`、协议或部署环境。

实际验证命令：

```bash
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '^(dcp_platform_api_server_test|dcp_platform_api_service_test|dcp_platform_application_config_test)$' --xml -- --parallel 2
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '^(dcp_transport_task_stream_test|dcp_transport_direct_delivery_stream_test|dcp_platform_application_config_command_test)$' --xml -- --parallel 2
cmake --build build/release --target dcp_platform --parallel 3
```

两组各 3/3 目标通过，共 151 个 GTest 用例，无失败或跳过；XML 位于 `test_reports/release/` 对应目标文件。
正式 `build/release/bin/dcp_platform` 增量构建通过，未安装到运行环境。
本轮 7 个手写 C++ 文件通过 `python3 scripts/verify.py format <文件清单>` 的 LLVM 18 格式检查；`git diff --check` 通过。

| 核对项 | 实际证据与结论 |
|---|---|
| 北向正文边界 | 新增真实 4 MiB 边界回归：Content-Length/chunked 均允许正好 4 MiB；声明 4 MiB + 1 在头阶段返回 413；四个 1 MiB chunk 后再发送一字节，在终止块前断连且不调用业务；后续合法请求可成功，额度已归还。 |
| 输入与结果分别限额 | 既有响应背压回归扩展为 5 MiB 结果，使用默认 4 MiB 输入策略，完整响应及发送尾部资源释放通过。 |
| Stream 单消息与总正文 | 新增 `FourMiBMessageLimitAllowsLargerCompleteInputAndResultAcrossChunks`：临时全局上限 4 MiB，通过现有 1 MiB 独立消息完整传输并逐字节回显 5 MiB + 17 字节二进制正文，检查一次完成与实际资源归还，排空后恢复全局值。 |
| HTTP chunked / TCP 分片 | DCP 接收器累计整个正文；固定版 brpc 普通 HTTP 同样累计正文，Stream continuation 也限制重组后的单条逻辑消息。分块上传或 TCP 分片均不能绕过对应总量限制。 |
| 普通 RPC | 单实例登记、节点心跳及执行控制消息是受限短元数据；`NodeControlClient::Report` 仍将全量实例放入一次 `ReportPlugins`。最多 4096 实例、每实例最多 64 个操作及启用操作、各名称最多 128 字节，仅名称字段的合法上限组合即可约 64 MiB，不能直接下调全局上限。 |

边界：目录尺寸结论来自现行协议与容量校验的静态推导，没有运行 4096 实例报告负载。
`NodeDirectory` 完整校验后一次提交并替换目录，不能直接拆成多次现有 `ReportPlugins`；后续整改需保留完整接收与原子提交语义。
4 MiB 全局上限的新回归覆盖直接 TaskStream；多跳 Relay 保持分块边界的结论来自源码核对与既有集成回归，未另加全局 4 MiB 专项。
未执行全量测试、Sanitizer 或安装部署；本轮不涉及结果跨重启留存和热数据调度。

## 2026-10-22：C++ BTL1 消费者移除重复有限值扫描

正式原核按既定策略将非有限幅值映射为 120 dB，插件编码前再次确认 TL 全部有限。
本次 C++ 示例依赖该数值保证，删除解码时的逐值 isfinite 扫描，仅校验 HTTP/BTL1 结构、容量、
完整长度和请求逐维匹配后交付；小端机器直接 memcpy，大端机器保留逐值转换。
NaN/±Inf 仍是固定 8 字节 binary64 位模式，不影响后续标量偏移。消费者不再拒绝人工构造正文中的
非有限数值，生产者有限值合同及算法数值兜底不变。Python 独立消费者保持其既有有限值检查。
同步更新协议说明、C++ 头文件和示例 README，不修改服务端算法、编码器或线上布局。

证据目录为 `build/verification/btl1-no-client-scan-20261022/`。探针将删除扫描前后的源码快照编入
同一可执行文件，使用与前次相同的数值生成规则；GCC 15.2、C++17、`-O3 -DNDEBUG`，未开启 fast-math。
预热后轮换测量顺序，两次独立运行各取九轮中位数，包含结构校验和回填，不包含 HTTP、求解或输入构建。
本次只对照是否扫描，未混入 JSON 解析工作负载；因此不与前次测量的绝对时间直接比较。

| TL 数量 | 保留扫描 | 删除扫描 |
|---:|---:|---:|
| 100,000 | 0.0364–0.0408 ms | 0.0103–0.0105 ms |
| 1,000,000 | 0.708–0.760 ms | 0.335–0.356 ms |
| 4,000,000 | 4.03–4.11 ms | 1.62–1.71 ms |

最大网格耗时减少 57.6%–60.5%。完整样本与编译参数为 `benchmark-{1,2}.json`、
`benchmark-command.json`，探针为 `DecodeScanBenchmark.cpp`；两版源码均保存在同一证据目录。
绝对耗时仅反映本机工作负载，不作为 CI 阈值或端到端性能承诺。

| 实际命令及范围 | 结果 |
|---|---|
| `python3 test/FastAcoustic/system/run_external_acoustic_tests.py --global-root /home/ss/workspace/Global/models/fastAfModel --json-include .offline-env/conan-home-v2/p/b/nlohme3b2989fe57fd/p/include --build-dir build/release --output build/verification/btl1-no-client-scan-20261022/external` | 实际桥、适配及两消费者重新编译；协议 14/14，combined 和 control_execution 各 13 场景通过；`external/*-tests.log` |
| 证据目录内强制逐值转换分支的 GCC `-O3` 消费者，运行 `test_dcp_fast_acoustic_client.py --client build/verification/btl1-no-client-scan-20261022/protocol-portable -v` | 14/14，含 NaN payload 和 ±Inf 的按位保留；`portable-command.json`、`portable-build.log`、`portable-tests.log`。不等同于大端硬件测试 |
| `python3 scripts/verify.py format examples/FastAcoustic/DcpFastAcoustic.cpp examples/FastAcoustic/DcpFastAcoustic.h test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp`；修改 Python 文件 AST；`git diff --check` | 通过 |

新增人工正文包含保留自定义 payload 的 NaN、+Inf、-Inf 及前后有限值，按位验证完整数组、维度及缓冲区尾部，
证明不改变位模式或后续数值位置；正式服务链仍返回经过兜底与有限值检查的结果。
网络测试使用独立 user/network 命名空间和 loopback，撤销 capabilities，不影响宿主服务；未部署或提交。

## 2026-10-22：FastAcoustic 非有限数值生成与兜底审计

本次只核对原核输入、声压/声强、Gaussian、TL 后处理及 BTL1 编码，不修改算法或取消消费者校验。
证据为 `build/verification/fastaf-numeric-audit-20261022/`。在当前 FastAcoustic.cpp 的证据目录副本
加入计数，链接当前 Release 原核其余对象；同一输入再调用未插桩的正式参考工具核对最终 BTL1 数组。
`NumericAudit.cpp`、`FastAcousticInstrumented.cpp`、`compile-command.json` 与 `instrumented-results.json`
记录探针、完整编译命令和各阶段计数；未将探针加入生产构建。

原核先以 complex<float> 声压计算 float 声强平方，Gaussian 使用 double 缓冲；随后 sqrt 转回 float。
非有限幅值被替换为 1e-6，最终得到 120 dB；小于 1e-8 的有限幅值被设为 1e-8，最终得到 160 dB。
上述替换是已确认的预期数值策略；中间 NaN/Inf 经兜底后应继续成功返回，不据此抛异常或报告求解失败。
编码器在写入 BTL1 前另有 all_of/isfinite 检查；消费者的有限值检查用于最终字节的协议校验，
不用于判定或拒绝已经按约定生成的 120 dB 结果。

基于正式 3×5 请求夹具，除所述字段外保持原值，实测如下；各行均返回成功且 message 为空：

| 场景 | 中间结果 | 最终 TL |
|---|---|---|
| RecvRange={Start:0,End:0,NRr:1}，接收深度仍为 20/50/80 m，声源为 50 m | 3 个声压中 1 个含 NaN；Gaussian 后 3 个声强全部非有限 | 3 个值全部为 120 dB |
| SBP.theta=[-180,180]、pat=[1e22,1e22]，Coherent | 声压全部有限；15 个 float 声强平方中 8 个溢出为 +Inf；Gaussian 后 15 个全部非有限 | 15 个值全部为 120 dB |
| 同一 SBP，Incoherent 或 SemiCoherent | 15 个声压全部包含 -Inf | 15 个值全部为 120 dB |
| freq=1e308，其余为默认值 | 15 个声压全部包含 NaN | 15 个值全部为 120 dB |

1e22 幅值和 1e308 Hz 属于极端输入，但均为有限数值且通过当前校验；不据此推断普通工况的发生频率。
本轮 15 个场景中，14 个成功场景的最终数组与未插桩参考工具逐值一致；零频率场景均拒绝。
零幅值、界外源等可得到现有约定的 160 dB 地板，不能仅凭 160 dB 判为失败。
原核还显式用 NaN 表示二维无定义的方位角等内部占位，这些值不属于 BTL1 TL 数组。

`cmake --build build/release --target dcp_fast_acoustic_local_reference --parallel 2` 确认参考工具无需重建；
`python3 scripts/run_tests.py release --regex '^dcp_fast_acoustic_(core|executor)_test$' -- --parallel 1`
重新编译并通过 2/2，完整输出见 `focused-tests.log`。探针观察到的中间非有限数值与最终 120 dB
成功结果符合上述兜底合同；不将此行为列为缺陷，也不建议改为异常或失败。本次按用户确认修正审计解释，
算法及既有验证结果不变。

## 2026-10-22：C++ BTL1 消费者取消中间 TL 数组

范围为 `examples/FastAcoustic/DcpFastAcoustic.cpp` 及其外部桥消费者回归；HTTP v4、BTL1 布局和五参接口不变。
有限值检查直接读取已完整接收的正文，小端机器以固定长度 memcpy 读取未对齐标量，全部校验成功后
整块复制至调用方缓冲区；大端机器保留逐值转换。删除中间 vector 的分配、初始化和逐值填充，
最大网格少一份 32,000,000 字节 TL 数组；不将此数值等同于进程 RSS 降幅。失败仍不修改输出与维度。

证据目录为 `build/verification/btl1-decode-20261022/`。性能探针直接编入修改前源码快照与当前源码，
同一数组采用 `40 + (index % 1234567) * 0.000013`，对照 nlohmann/json 数组 parse、提取 vector、
有限值检查和回填；不计文本生成、HTTP 或求解。环境为 x86_64 WSL、Core Ultra 9 285H、
GCC 15.2、C++17、`-O3 -DNDEBUG`，未开启 fast-math；预热后轮换测量顺序，两次独立运行各取九轮中位数。

| TL 数量 | 原实现 | 当前实现 | nlohmann/json 数组 |
|---:|---:|---:|---:|
| 100,000 | 0.120–0.126 ms | 0.042–0.043 ms | 9.92–10.11 ms |
| 1,000,000 | 2.22–2.42 ms | 1.68–1.74 ms | 104.25–104.35 ms |
| 4,000,000 | 8.27–8.40 ms | 5.41–5.58 ms | 412.68–417.12 ms |

最大网格耗时减少 32.5%–35.6%；仅把逐值写入换成中间数组的 memcpy，在该规模未得到稳定收益，
因此最终同时移除了中间数组。结果限于本机与上述工作负载，不作为 CI 时间阈值或端到端性能结论。
完整样本、编译命令及探针见 `benchmark-final-{1,2}.json`、`benchmark-command.txt`、`DecodeBenchmark.cpp`。

| 实际命令及范围 | 结果 |
|---|---|
| `cmake --build build/release --target dcp_fast_acoustic_local_reference --parallel 2` | 参考工具构建通过；示例不在默认生产构建内，由下述显式入口重新编译 |
| `python3 test/FastAcoustic/system/run_external_acoustic_tests.py --global-root /home/ss/workspace/Global/models/fastAfModel --json-include .offline-env/conan-home-v2/p/b/nlohme3b2989fe57fd/p/include --build-dir build/release --output build/verification/btl1-decode-20261022/external` | 实际外部桥、适配和两个消费者重新编译；协议 13/13，combined 与 control_execution 各 13 场景通过；`external/*-tests.log` |
| 证据目录内强制逐值转换分支的 GCC `-O3` 消费者，运行 `test_dcp_fast_acoustic_client.py --client build/verification/btl1-decode-20261022/protocol-portable -v` | 13/13；`portable-build.log`、`portable-tests.log`。只替换本机字节序探针返回值，验证转换逻辑，不等同于大端硬件验收 |
| Clang 18 `-O3 -DNDEBUG -Wall -Wextra -Werror` 编译当前适配和消费者，运行 `test_dcp_fast_acoustic_client.py --client build/verification/btl1-decode-20261022/protocol-clang -v` | 13/13；`clang-toolchain-build.log`、`clang-tests.log`；通过 `--gcc-install-dir` 指向现有 GCC 标准库，完整编译命令为 `clang-command.txt` |
| `python3 scripts/verify.py format examples/FastAcoustic/DcpFastAcoustic.cpp test/FastAcoustic/integration/DcpFastAcousticClientTest.cpp`；修改 Python 文件 AST；`git diff --check` | 通过 |

网络测试在独立 user/network 命名空间开启 loopback 后撤销 capabilities，不占用宿主测试端口。
新增位模式回归包含负零、负有限值、最大有限值、最小正规数、最小次正规数及 1/3；
NaN/±Inf 分别位于首、中、尾时均拒绝且不修改输出；400 万值、截断、尾随字节和并发合同继续覆盖。
未运行全仓检查、Sanitizer、ARM 或大端硬件测试；未改服务端实现、部署或提交。

## 2026-10-22：按 PID 与启动 tick 确认本次服务登记

将启动确认改为操作系统进程身份，删除 DCP_INSTANCE_ID 注入、StartupIdentity、initialInstanceId 及其测试。
服务自行生成每代业务 UUID，继续用于登记、租约、路由和迟到回调隔离；watchdog 直接持有 Process、PID 和
从 /proc/pid/stat 读取的第 22 字段 start_ticks。C++ 与 Python 均保留原始 tick，不做墙钟或毫秒转换。
本轮不改变 READY=1 的 systemd 通知、运行期退出监督、单一控制节点拓扑、Model 无实例 YAML 或业务调度规则。

登记公共值和 RPC v13 增加 process_id/process_start_ticks，沿 PluginDirectory、节点报告及控制端汇总保留。
进程字段随实例冻结，重复登记不得更改；旧发送方的 0/0 可登记，部分值或超出支持整数范围的值拒绝。
运行投影升为格式 14，默认 data/platform_runtime_v14.db；元数据新增 owner_start_ticks，插件行新增可空
process_id/process_start_ticks。静态身份库 Schema 12、HTTP v4、RPC v13 和 Model ABI 保持不变。
旧投影 10 至 13 只读标为 historical，不能证明启动完成；程序与部署工具须配套升级。

验收要求：本次 PID/tick、Platform ready、local 节点归属、端点/名称和新鲜快照同时匹配；返回成功前再次确认
双方子进程仍存活、未停止且未超期。PID/tick 只解释本机同一 PID 命名空间内的进程，不替代业务 UUID。

证据目录为 `build/verification/process-startup-20261022/`。实际命令与结果如下：

| 命令及范围 | 结果 |
|---|---|
| `DCP_BUILD_JOBS=3 DCP_OFFLINE=1 bash scripts/build.sh release` | 正式生产构建通过；`build.log` |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 2` | 101 个目标覆盖，首轮 98 项通过；三项夹具遗漏进程字段或共用投影路径，修正后复验通过；`tests.log`、`recheck.log` |
| `run_tests.py release --regex '^dcp_(infra_process_identity\|transport_execution_codec\|platform_(projection_runtime_db\|execution_plugin_directory\|execution_lifecycle\|api_service\|execution_instance))_test$' -- --parallel 2` | 最终源码 7/7；覆盖进程 stat 解析、可选/部分/溢出字段、冻结重登、双范围投影及真实退出；`focused-final.log` |
| `run_tests.py release --regex '^dcp_scripts_(watchdog\|dcpctl_status\|dcpctl_output\|deployment_control\|start_stop\|component_packages\|package_install\|build_delivery\|target_dependencies)_test$' -- --parallel 2` | 首轮 8/9，交付测试的 Popen mock 补齐 PID 后剩余目标复验通过；包含真实安装包、Model 多实例、角色切换及重装；`scripts.log`、`delivery-final.log` |
| `python3 test/scripts/test_dcpctl_status.py`、watchdog 脚本目标 | 状态读取 24/24；watchdog 49/49，含 PID 相同但启动 tick 不同、未知进程字段、陈旧快照、退出、取消、超时回收及不预知服务 UUID；`status.log`、`watchdog.log`、`scripts.log` |
| `python3 scripts/verify.py format`，显式选择本轮手写 C++；修改 Python 文件 AST；`git diff --check` | 32 个 C++ 文件、Python 语法及差异检查通过；`format.log`、`source-check.log` |
| `python3 scripts/verify.py tidy --mode release`，选择进程采集、编解码、投影和装配 | 通过；仍有既有复杂度、命名等提示，不为指标扩大重构；`tidy.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、源码归属、实际头依赖、独立链接和动态库检查通过；`dependencies.log` |

核心及部署验证在独立 user/network 命名空间开启 loopback 后撤销 capabilities，避免绕过文件权限；未停止宿主服务。
control 加多个 execution、combined、combined 加 execution 的真实 Model 和声学链路均覆盖 PID/tick 落库及原始任务结果。
初轮夹具失败保留原日志，不作为通过结果。未运行真实 systemd/cgroup、ARM、多机器实网或 Sanitizer；未提交、推送或部署。

## 2026-10-22：每节点运行投影与启动确认

目标是单一控制节点（control 或 combined）配合 execution 节点；每个 Platform 代次唯一拥有本机
RuntimeDb/NodeProjection。格式 13 区分 local 与 cluster，元数据和两种范围在完整快照事务中提交。
watchdog 以本次 spawn UUID、PID、角色、端点及新鲜投影确认启动，替换子进程 READY 管道；
运行期继续观察真实子进程退出。Model 保持每个导入模型一个进程，不使用实例 YAML。
本轮不增加多控制副本、运行期健康探测、HTTP/RPC 接口或静态身份库迁移。

验收覆盖首次 UUID 消费及重启换代、三角色启动回滚/排空、投影双范围/事务回滚/恢复/所有权、
启动确认的旧身份/陈旧快照/取消/退出/超时回收、在线离线状态，以及真实 Model 和声学消费者。
静态身份库仍为 Schema 12，HTTP v4、RPC v13、Model ABI 和声学 BTL1 不变。

证据目录：`build/verification/runtime-startup-20261022/`。

| 实际命令与范围 | 结果 |
|---|---|
| `DCP_BUILD_JOBS=3 DCP_OFFLINE=1 bash scripts/build.sh release` | 正式生产构建通过；`build.log` |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 2` | 86 个目标覆盖，84 项首轮通过；2 项权限用例受命名空间能力影响，撤销能力后均复验通过；`tests.log`、`permission-tests.log` |
| `run_tests.py release --regex '^dcp_(platform_job_(registry\|result_store)\|infra_startup_identity)_test$' -- --parallel 2` | 3/3，含新的环境 UUID 校验目标；`permission-tests.log` |
| `run_tests.py release --regex '^dcp_platform_projection_runtime_db_test$'` | 1/1，补充双范围及元数据一起回滚、恢复提交，以及初始化路径故障恢复；`atomic-tests.log` |
| `run_tests.py release --regex '^dcp_scripts_(watchdog\|dcpctl_status\|dcpctl_output\|deployment_control\|start_stop\|component_packages\|package_install\|build_delivery\|target_dependencies)_test$' -- --parallel 2` | 9/9；完整包手工安装、角色切换、Model 两实例和两个版本、重启重装及卸载均通过；`scripts.log` |
| `python3 test/scripts/test_dcpctl_status.py`；`python3 test/scripts/test_watchdog.py` | 24/24 与 49/49；最终路径解析、旧格式只读、新鲜度、同快照展示、同名旧代不冒充本次登记，以及启动交付前停止竞争复验；`status-final.log`、`python-final.log` |
| `python3 scripts/verify.py format`，显式选择本轮 C++ 文件 | 34 个文件通过；`format.log` |
| `python3 scripts/verify.py tidy --mode release`，选择投影、身份和生命周期编译单元 | 检查通过；仍有 Initialize 复杂度、项目命名及公共头等提示，不扩大为无关重构；`tidy.log`、`tidy-final.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、源码归属、实际头依赖、独立测试链接及动态库检查通过；`dependencies.log` |
| 修改的 Python 文件 AST 与 `git diff --check` | 通过；`source-check.log` |

新增正式 `dcp_platform_combined_remote_e2e_test` 验证 combined 加 execution 的两种 Model ABI、
真实调用、插件换代与重新登记；原 control 加多个 execution 和 combined 单节点链路同步验证每节点
元数据和本机插件 UUID。声学 combined/control_execution/multi_node 链路继续通过。

网络测试使用独立 user/network 命名空间，不停止宿主既有服务。权限用例在开启 loopback 后使用
`setpriv --bounding-set=-all --inh-caps=-all --ambient-caps=-all` 撤销能力，避免绕过文件权限导致错误结论。
首次失败日志保留，不记为通过；投影与脚本的中间合同断言、夹具竞争均修复后复验。
本轮未运行真实 systemd/cgroup 专项环境、多机器实网、ARM 或 Sanitizer；systemd READY=1 保留并通过
watchdog 通知合同验证。未部署、发布、推送或提交。

## 2026-10-21：BTL1 头部简化与 FastAcoustic 模块整理

尚未发布的 BTL1 v1 原地改为 12 字节头：`BTL1`、两个小端 uint32 维度，随后为深度主序 binary64 TL 数组。
删除独立版本、头长、标量类型、flags、载荷长度和实际线程数字段；默认 3 × 5 网格从 152 字节变为 132 字节。
编码与 C++ 解码根据标识长度和字段类型的 sizeof 连续推导偏移、头长与标量步长；编译期分别确认 double 为
64 位和 IEEE754 表示。黄金测试独立保留 12/8 字节期望，不依赖生产布局常量。

C++ 示例通过内部 TlField 和 DecodeBtl1Field 组织完整结果，依次检查头部、容量、精确长度、请求逐维匹配
和有限数值，全部成功后才更新输出。Python 在原有一次 JSON 解析中提取请求网格，不复制完整 TL 数组。
摘要和 Postman 展示删除实际线程数，线程配额通过同次执行日志验证；多节点日志分别记录字节位置。
模块全部 11 个手写 C++ 文件通过 LLVM 18 格式检查，8 个相关 Python 脚本通过语法检查。
Main、初始化、快照和停止流程保持；阶段时刻初始值改为已有请求开始时刻，未增加时钟采样。
本次未修改 resources/fastaf、外部 Global 源码、公共框架、物理输入、HTTP v4、RPC v13 或项目依赖。

证据目录为 `build/verification/btl1-simplification-20261021/`，数值和集合汇总见 `final-summary.json`。
起点 Linux Git 工作区干净，`preexisting.diff` 保存了实施前差异。以下均为本次实际结果。

| 命令与范围 | 结果及证据 |
|---|---|
| 修改前构建参考工具，同一请求分别设 Coherent/Incoherent/SemiCoherent、NumThreads=1 | 保存三组旧 152 字节结果；`*-before.btl` 和对应 JSON |
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug`，以及 release | 两模式正式构建通过；`debug-build.log`、`release-build-1.log` |
| `python3 scripts/run_tests.py debug --suite fast_acoustic -- --parallel 1` | 首轮 6/7；新线程日志断言误匹配同请求快照行，失败保存在 `debug-tests.log` |
| 修正后正式入口选择 Debug executor 与三种 HTTP 拓扑 | 4/4；`debug-affected-recheck.log`。与首轮未受影响的 core、thread_pool 和消费者合同测试共同覆盖全部 7 项 |
| `python3 scripts/run_tests.py release --suite fast_acoustic -- --parallel 1` | 7/7，63.02 秒；`release-tests.log` |
| 最终 sizeof 调整后，底层 CMake 重建两模式正式插件和参考工具，再由正式测试入口选择 executor | Debug、Release 各 1/1；`*-sizeof-build.log`、`*-sizeof-executor.log`。此后未改生产代码 |
| `python3 scripts/run_tests.py release --suite scripts --regex '^dcp_scripts_component_packages_test$' -- --parallel 1` | 1/1，106.84 秒；`package-tests.log`，覆盖临时安装和实际声学响应 |
| `run_external_acoustic_tests.py`，指定实际 Global 桥、Release 编译数据库中的 JSON include 根及新证据目录 | 最终重编适配和两个消费者通过，协议客户端 12 项测试通过，combined/control_execution 两拓扑各 13 场景通过；`external-tests-1.log`、`external-1/` |
| Python 独立消费者合同测试 | 41 场景通过，含 400 万值成功、超限、旧布局、短头、相同乘积维度交换、NaN/±Inf、失败保留原文件 |
| 最终参考工具重算三种单线程模式，分别比较旧正文 `[32:]` 与新正文 `[12:]` | 三组数据区逐字节一致，新结果均为 132 字节；`*-after.btl`、`final-summary.json` |
| Newman 对两份原集合运行正常链路、错误边界和连接模式 | 每份 11 请求、24 断言，失败 0；每份两次声学响应均为 132 字节；`postman-live-2/*-report.json` |
| 两集合 4 个声学脚本的局部功能验证与结构核对 | 76 用例通过，含深度主序、坐标和值、40×40 截取及导出无 NumThreads；请求正文、URL 和变量保持 |
| `python3 scripts/verify.py format`，显式选择模块 C++；`verify.py tidy --mode release`，选择两个正式实现 | 格式及最终 tidy 通过；保留 4 条公共框架既有命名提示；`format-final.log`、`tidy-sizeof-final.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 首轮缺少 8 个独立核心测试对象；补构建后通过，最终源码再次通过；`dependency-prerequisites.log`、`dependencies-1.log` |
| 8 个 Python 文件 AST 检查、两集合 JSON/脚本检查、`git diff --check` | 通过 |

网络测试运行于独立 user/network 命名空间，仅开启 loopback 后撤销 capabilities；未停止既有服务。
CLI 和 Newman 仅临时放在忽略的构建证据目录，未增加项目依赖、登录账号或上传运行结果。
官方 Postman CLI 的报告选项要求登录，初次尝试未通过；随后改用 Newman，清除本地测试子进程的代理设置后
完成真实请求。相关失败日志保留，不作为通过证据。

未执行 systemd 专项环境、ARM 实机、多机器实网、Sanitizer 或桌面 Visualize 人工查看；
systemd 消费脚本通过语法检查，表格数据及截取行为通过脚本验证。未提交、部署、推送或发布。

## 2026-10-21：插件入口与公共配置冗余清理

最终方案覆盖两个正式 Main 和公共框架。FastAcoustic 自有参数由 11 项减至 config、describe_config、inspect、verify 四项。
正常启动和配置描述读取实例 YAML，verify 只读取其中的 plugin_db，inspect 直接输出编译发布并拒绝 config。
删除独立部署参数、CLI 覆盖及无 YAML 启动分支；检查模式互斥。

Model 继续保持每个导入模型一个独立进程，无实例 YAML；model_dir、plugin_db 和各实例原生部署参数保留。
用户明确该边界后，已逐项撤回本轮 Model YAML、生成逻辑、安装模板及调用者变更；
Model 不引入 YAML，原有部署与安装规则保持。进一步删除 Model 的 ReadLimit、ProcessOptions 两段间接组装，
在服务分支直接形成完整 PluginProcessOptions；-1 的继承语义只在原生 CLI 边界解释，公共校验接纳有效并发。
日志路径与诊断配置归入同一份选项，两个 Main 及 RunPluginProcess 同步移除独立日志路径传参。
公共 YAML 删除无生产用途的 max_running 解析，声学明确拒绝覆盖；内部容量装配与测试注入继续保留。
文档补充两个插件配置来源不同的原因，模型包格式、Schema 12、HTTP v4、RPC v13、BTL1 和 Model ABI 保持。

证据位于 `build/verification/plugin-cli-20261021/`；framework-* 对应本次最终源码，scope-corrected-* 仅为前阶段证据。

| 命令与范围 | 结果 |
|---|---|
| `DCP_BUILD_JOBS=3 DCP_OFFLINE=1 bash scripts/build.sh release` | 正式生产构建通过；framework-build.log |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '(^dcp_plugin_\|^dcp_model_\|^dcp_fast_acoustic_http_\|^dcp_scripts_(component_packages\|dcpctl_status\|deployment_control\|build_delivery\|dev_entrypoints\|package_install)_test$\|^dcp_platform_m1_\|^dcp_(http_e2e\|platform_(combined_e2e\|multi_node_e2e))_test$)' -- --parallel 2` | 35/35，157.95 秒；14 个公共框架目标、Model 原生 CLI/进程、M1 消费者、两种插件及平台链路和安装/打包；framework-tests.log |
| `python3 scripts/verify.py format`，显式选择本轮 7 个手写 C++ 文件 | LLVM 18 格式通过；framework-format.log |
| `python3 scripts/verify.py tidy --mode release`，显式选择两个 Main、两个框架实现及选项测试 | 全部退出 0；既有命名、复杂度与 optional 转换提示保留，未新增抑制；framework-tidy.log |
| 三个修改的 Python 脚本 AST、`git diff --check`、公共运行入口调用者扫描 | 全部通过；两种正式 Main 均使用收敛后的二参数运行入口 |

测试在独立 user/network 命名空间内运行：`unshare -Un --map-current-user --keep-caps`，只开启新命名空间的 loopback，
安装与运行只作用于测试临时目录。打包所需 patchelf 仅下载解包至既有约定的 build/package-tools，没有系统安装。
未执行 Debug、全仓检查、Sanitizer、ARM 实机或 Docker 镜像构建；未提交、部署、推送或发布。

## 2026-10-21：统一插件执行模型整体验收

插件实体只有 `Plugin::Execute(request, context)`，FastAcoustic、Model 和测试插件采用单继承。
原 Compute/Workflow 能力接口、RTTI 查询和操作种类已删除；统一上下文在同一次原生线程执行中支持
本地计算、单次/集合/惰性子调用和结果消费。上下文及调用句柄只借用当前执行，不跨线程共享或越过返回。

ExecutionRuntime 统一维护初始有界队列、看门狗、通知和真实退出；ChildCallSession 只维护当前栈的子调用。
会话、持有输入和业务活动分别计费，子调用等待让出活动，恢复不重新进入初始队列。
执行节点同锁授予节点及准确实例的活动许可；递增序号、重复/乱序、释放墓碑和原许可查询共同防止重复扣减或执行。
取消和 Returned 不归还仍可能执行的额度，明确释放或真实 Drained 才提供归还依据。

公共及相关内部 RPC 已切换为 v13，移除操作 kind 和节点 compute_capacity，并将原字段编号及名称设为 reserved。
控制目录仅按存活会话选择目标；运维投影为格式 12，默认 `platform_runtime_v12.db`，工具保留旧投影只读回退和未知库保护。
HTTP v4 业务入口、原始正文、BTL1、Model ABI 和静态身份库 Schema 12 保持；Platform 与插件须同步重新构建。

证据目录为 `build/verification/unified-execution-20261021/`。下表只记录本轮实际执行，不把历史验收当作当前证据。

| 命令与范围 | 实际结果及证据 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 ./scripts/build.sh debug` 与同命令 `release` | 两模式正式生产构建通过；最后删除无用本地活动账本后再次增量通过，见 `debug-build-cleanup.log`、`release-runtime-build-final.log` |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py <debug或release> --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic --suite scripts -- --parallel 3` | 两模式均选择并重编 108 项；普通网络环境中完整运行分别 107/108，157.31 秒和 114.04 秒。唯一失败均为打包测试绑定固定 8720 端口时遇到既有监听，见 `debug-suites-final.log`、`release-suites-final.log` |
| 夹具修正后，在独立 user/network 命名空间内使用上述相同正式入口完整执行七套件，`DCP_BUILD_JOBS=2 DCP_OFFLINE=1`、`--parallel 3` | **Debug 108/108，245.82 秒；Release 108/108，194.38 秒**，两模式同轮完整通过且退出 0；`debug-suites-isolated-complete-attempt2.log`、`release-suites-isolated-complete-attempt2.log` 及对应退出码文件 |
| 独立 user/network 命名空间中的正式 `run_tests.py`，准确选择 `dcp_scripts_component_packages_test` 及 plugin 的 runtime、execution_runtime、host_lifecycle、unified_execution 四目标 | Debug **5/5，137.02 秒**；Release **5/5，91.36 秒**。打包失败项及最后运行时清理均完成复验，见 `debug-isolated-recheck.log`、`release-isolated-runtime-recheck.log`；未停止或修改既有服务 |
| 正式入口准确重编 `dcp_platform_api_service_test`，再按 `--gtest_filter=PlatformHttpInputBudgetTest.JobInputTransferReturnsHttpBudgetBeforeRootInvocationCompletes --gtest_repeat=50` 重复具体用例 | 两模式完整 API 目标通过，预算用例各连续 **50 次通过**；`debug-http-budget-build.log`、`debug-http-budget-repeat.log`、`release-api-budget-stability.log` |
| ASan/UBSan，重配并重建 `build/fast-acoustic-asan`，CTest 精确选择执行、子调用、统一集成、Host、交付、活动客户端、TaskStream、直接流、节点许可/RPC及错误贯通共 11 目标 | 最后源码复验 **11/11，8.78 秒**；`asan-configure-cleanup.log`、`asan-build-cleanup.log`、`asan-tests-cleanup.log` |
| `python3 scripts/verify.py format`，显式选择本轮仍存在的手写 C++ 文件 | LLVM 18，**129 个文件通过**；清单 `format-files.txt`，输出 `format.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 及同命令 `build/release` | 两模式的生产禁链、核心源码、实际头依赖、独立测试链接及动态库检查通过；`debug-dependencies.log`、`release-dependencies-final.log` |
| `git diff --check`；生产、测试、配置及构建文件的旧接口/操作种类扫描 | 通过；仅保留故意构造 v12 服务描述符以验证拒绝旧协议的测试，历史验证文档保留原始语境 |

新增集成回归在节点和实例活动上限均为 1 时运行两个竞争根任务，覆盖同实例及跨实例的
本地计算→子调用→本地计算→子调用→结果处理，核对实际活动峰值、准确父子身份及原线程恢复。
许可账本和真实 RPC 回归覆盖双层额度、某实例满额不阻塞其它实例、旧代隔离、重复/乱序、响应丢失及关闭后查询/释放。
取消、看门狗、非协作执行、回调重入、原生线程阻塞、零字节尾部、惰性结果释放与部分初始化失败的现有有效回归已迁移。

本轮还修正了启动/停止接管竞态、异常路径丢失子继续事实、迟到子输入捕获提前排空、恢复查询之间的通信尾部空窗，
以及许可边界失败绕过有界清理的问题。故障回归先占住清理额度，确认作者栈不会提前展开，且普通异常捕获不能在未恢复正常许可时继续业务。
初轮构建/测试失败日志保留，不用后续复验结果覆盖失败历史。

继续完整隔离复验时，Debug 首轮 108/108（246.21 秒），Release 首轮 107/108（195.61 秒）。
Release 暴露 HTTP 输入预算夹具仍将初始队列设为 0，却要求第二请求等待；此前通过依赖于任务记录可见与运行时拒绝的调度时序。
仅为该预算测试明确设置 1 个队列名额、5 字节排队输入预算，其余 API 测试保留零队列。
保留首输入阻塞、第二任务被接纳、首响应未完成时 HTTP 预算已归还，以及两次实际业务调用及原错误码的断言。
第二响应的状态断言改为致命断言，避免错误响应缺失 external_code 时产生无关异常；生产实现保持。
修正后的完整隔离复验两模式均 108/108，原失败日志和各 50 次预算用例稳定性日志保留。

隔离复验只在新命名空间开启 loopback，再撤销 bounding/inheritable/ambient capabilities；安装仅作用于测试临时目录。
Sanitizer 保持 `detect_leaks=1:halt_on_error=1:strict_string_checks=1` 和 `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，
只使用既有 `test/sanitizers/BrpcLeak.supp`。未重新插桩的 Conan 依赖、全量 TSan、ARM 实机和多机器实网不在覆盖范围。
验收完成时未提交、部署或发布；后续提交按用户授权执行。

## 2026-10-21：统一执行模型的控制目录与运维投影专项

控制目录只预留存活会话；任务树允许所有合法已绑定操作发起子调用。控制端原有操作种类和静态计算信用已删除，
活动额度由执行节点授予。运维投影采用格式 12，删除操作种类列，默认路径为 `data/platform_runtime_v12.db`；
只读工具依次兼容 v12、v11、v10，并保留受管标记及未知数据库保护。

- `python3 scripts/run_tests.py debug --regex '^dcp_platform_(task_tree|node_directory|node_service|task_coordinator|projection_runtime_db|node_control_rpc|node_control_client)_test$' -- --parallel 2`：七个消费者准确重编成功，首轮 6/7；投影测试 28 项中唯一失败为遗漏的旧格式 11 断言，其余消费者全部通过。
- 修正该断言为格式 12 后，`python3 scripts/run_tests.py debug --regex '^dcp_platform_projection_runtime_db_test$' -- --parallel 2`：准确重编并通过 1/1，内部 28 项全部通过。修正不影响已通过的其余六个消费者。
- `python3 test/scripts/test_dcpctl_status.py`：19 项通过，包含 v12 优先、v11/v10 只读回退、同一事务快照和读取不修改字节/mtime。
- 上述生产、测试及现行架构文档的 `git diff --check` 通过。

本专项未执行 Release、完整进程系统测试或 Sanitizer；统一运行时、活动许可及插件的验证由整体验收另行记录。
测试只操作临时数据库与回环服务，未提交、部署或发布。

## 2026-10-21：移除上线前的历史静态库迁移

用户确认当前尚未上线，没有必须保留的旧部署库，因此删除静态 `plugin.db` 的历史迁移能力。
移除迁移目录的 15 个 SQL/映射文件、迁移脚本、专用测试和 4 个旧 Schema 夹具，共 21 个文件；
删除对应 CTest 注册，混合测试移除 14 个迁移用例，保留 34 个当前格式用例并增加格式拒绝回归。
当前 Schema 12、预置目录、生成/登记和 C++ 身份解析实现保持原样；其它格式仍拒绝，开发库按当前 SQL 基线重建。
现行架构、参考、部署和目录说明同步更新。下方历史记录按当时状态保留，本节取代其中保留迁移能力的决定。

| 实际命令 / 范围 | 结果及边界 |
|---|---|
| `cmake -S . -B build/debug` | 使用已配置 Conan 工具链重新生成成功；CTest 目录无迁移测试，保留当前身份库测试 |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py debug --regex '^(dcp_scripts_(plugin_db\|package_install\|build_delivery\|run_tests_suites)_test\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 首轮 3/5：当前身份库 35 项、身份解析及测试选择合同通过；构建交付和安装测试因沙箱禁止创建 socket 失败，不计为通过；消费者构建显示 `ninja: no work to do` |
| `unshare --user --map-current-user --net --keep-caps bash -c 'ip link set lo up && exec setpriv --bounding-set=-all --inh-caps=-all --ambient-caps=-all env DCP_BUILD_JOBS=2 python3 scripts/run_tests.py debug --regex "^dcp_scripts_(build_delivery\|package_install)_test$" -- --parallel 2'` | 独立 user/network 命名空间，仅开启回环后撤销 capabilities；复验 2/2，构建交付 31 项、安装与 Model 导入 104 项全部通过；安装仅作用于测试临时目录 |
| `python3 scripts/generate_plugin_catalog.py --check`；修改 Python 的 AST/空白检查；`git diff --check` | 均通过；原有 34 项当前格式用例及辅助方法经 AST 比较保持原样，现行源码/测试/文档扫描无失效迁移引用 |

未操作已有开发数据库、安装根或服务，未提交。未执行 Release、全仓或完整包系统测试；
当前建库测试已覆盖 CMake 组件安装的 SQL 内容，安装回归覆盖现有身份保留、导入及失败回滚。

## 2026-10-21：静态库仅维护身份（Schema 12）

本轮承接 Schema 11 未提交改动，保留其它在途工作；初始补丁、状态及涉及文件副本位于
`build/verification/plugin-identity-only-20261021/`。目标是删除静态 plugin_release 表，plugin 六列身份保持，
Model 实际版本取包元数据，Builtin 实际版本取程序编译合同。新版本不需要预登记 SQL。

阶段：SQL/生成/登记仅维护身份；宿主及安装导入只查询身份；显式迁移与直接消费者、现行文档同步；统一验证。
涉及静态库、插件 application、Model/FastAcoustic 入口、打包/部署工具和对应测试；
运行时 PluginRelease、HTTP v4、RPC v12、ABI、任务执行和生命周期合同保持，不操作实际部署库，不提交。
静态格式变更为 12，程序及工具拒绝旧格式；运维投影格式 11 属于独立版本域。

验收：同一模型新版本无需改静态库；不同版本可同时登记、执行；身份缺失、歧义、adapter 或包内 ID 错配仍拒绝；
导入和原生查询不改库，安装/导入失败保留事务回滚。v11 全身份行保留；v10 及旧链绕过已取消的版本相等政策，
先按冻结历史规则验收，再保留唯一稳定包名并删除发布行；有损身份合并仍拒绝。预检、备份、权限及原库保护保持。

实现及直接消费者已完成，当前预置 SQL 每模型仅一条身份登记；包清单 registration 仅投影身份字段。
ResolvePluginIdentity/ResolveModelIdentity 只返回身份，Model 从包版本构造运行 PluginRelease，
FastAcoustic 保持编译版本；ModelPackage 的模型版本字段命名为 modelVersion。

| 实际命令 / 范围 | 结果及证据 |
|---|---|
| `DCP_OFFLINE=1 DCP_BUILD_JOBS=3 bash scripts/build.sh debug` 及 `release` | 两模式正式程序通过；`build-debug.log`、`build-release.log` |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --regex '^(dcp_scripts_.*\|dcp_model_.*\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 非空选择 23 项，首轮 22/23；`selection-debug.txt`、`tests-debug.log`。完整包消费者修正测试快照后单独通过，合计覆盖全部 23 项 |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --regex '^dcp_scripts_component_packages_test$' -- --parallel 1` | 最终 1/1，CTest 138.66 秒；`tests-debug-component-final.log`。真实包 SQL 初始化、只读导入、两种 ABI、三拓扑、角色切换、重装和卸载通过；同身份 1.5/1.6 两版本同时在线登记并计算 |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '^(dcp_model_.*\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 5/5，CTest 4.09 秒；`tests-release.log`。实际包 9.7 的 HTTP 发布版本和计算、静态库字节不变均通过 |
| 统一 Debug 内的 `test_generate_plugin_db.py`、`test_migrate_plugin_db.py`、`test_package_install.py` | 48、15、104 项回归通过；含版本缺失/变化不影响静态登记、历史不同版本可迁移、只读库预检与备份、安装/导入失败回滚；安装直接检查另见 `package-install.log` |
| `python3 scripts/generate_plugin_catalog.py --check` | 14 条预置身份 SQL 与显式 JSON 源一致，不消费版本；`catalog-check.log` |
| `python3 scripts/verify.py format` 精确十个手写 C++ 文件，最后 ModelProcess 断言再精确检查；`tidy --mode debug` 精确 Resolver、ModelMain、ModelPackage、FastAcousticMain | LLVM18 通过；`format.log`、`format-final-consumer.log`、`tidy.log`。六条唯一提示为既有 API 头命名/初始化和已检查成功的 optional 值返回模式，未新增抑制 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、实际头依赖、独立消费者链接及动态库检查通过；`dependencies-debug.log` |
| 十一个修改 Python 的 AST、相关范围 `git diff --check`、29 个实现/测试文件的 SHA256 闭包检查 | 通过；`diff-check.log`、`source-snapshot.json`、`source-closure.json` |

首轮完整包测试把第二次导入后的数据库字节与早期快照比较，中间合法的组件重装已写过库，因此断言失败。
快照改为紧邻第二次导入之前获取，再通过完整包复验；不修改生产实现、不放宽只读导入要求，首轮失败日志保留。
其余 22 项及 Release 通过后只改了该测试断言取点；最后的原生 9.7 发布版本断言已由两个模式重编并执行。
工作区存在其它任务的 CMake/Platform 在途改动，保留其内容；本轮闭包检查和格式选择仅覆盖上述身份整改文件。

网络/进程验证由保存的 run-debug.sh、run-release.sh、run-component-final.sh 创建独立 user/network namespace，
保留 UID 1000，开启回环后撤销 capabilities；静态库、安装根、命令入口、载荷和算法进程仅作用于测试临时目录。
未执行全仓测试、Sanitizer、aarch64 实机、多机实网或生产部署；运行时协议和生命周期不属于本轮变更。

## 2026-10-21：状态归属与浅封装继续收敛

承接本日架构整改，针对用户提出的结构收益不足继续实施四项删减：控制 RPC 删除单消费者辅助类、
两生产文件和独立库目标；准备记录不再持有预算副本；退出报告节点身份只存账本；
实例启用用单写入端口返回旧值，失败只回滚目标值。没有新抽象、依赖或协议变化。
前轮缺陷和所有权修复保留，不用其通过结果代替本阶段结构验收。
问题证据、最终维护入口、删减数量和全部命令见
[整改记录第 11 节](remediation/business-fact-ownership-review-2026-10-20.md#11-2026-10-21继续收敛状态归属与浅封装)。

等待并行 Schema 12 / Model 任务完成后，以共同源码执行本阶段验证；该格式变化不属于本轮。
独立证据根为 `build/verification/architecture-20261021/structure/`，启用精确脚本在同父目录 `enable-port/`。

| 实际命令 / 范围 | 结果及证据 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug` 及 `release` | 两模式正式构建通过；debug/release-production |
| 官方 `run_tests.py <mode> --regex` 选择新控制 RPC、插件六消费者及部署两组 | 两模式各 9/9，重编后通过；debug/release-targeted |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py <mode> --suite transport --suite platform --suite plugin_framework --suite scripts --suite model --suite fast_acoustic -- --parallel 3` | Debug/Release 各 105/105；CTest 293.40/230.24 秒；debug/release-six-suites |
| 最终 `--regex '^dcp_platform_task_control_rpc_test$'` | 最后仅测试常量改名，两个模式各精确重编 1/1；debug/release-rpc-final |
| ASan/UBSan 准确重编并实际运行 17 个流、执行、任务及插件消费者 | 17/17、14.79 秒；asan-build-final、asan-tests、asan-selection.json、asan-results.xml |
| 六文件 LLVM18 format，四 cpp 官方 tidy，最终测试文件精确补查 | 均退出 0；format、tidy、format-test-final、tidy-test-final，最终 16 条提示已评估，未新增抑制 |
| 两模式 `check-target-dependencies.py` 及真实 Ninja 目标图 | 实际头、链接、动态库与独立消费者通过；旧辅助库目标不存在；dependencies-debug/release、target-removal.json |
| 两组精确脚本、AST、旧引用零、diff 及源码摘要闭合 | 45/45、31/31（新增 3）；enable-port、static、source-closure.json，Proto/Conan/VERSION 不变 |

全选择、补充精确消费者与插桩记录共同覆盖最终源码，未将测试标识符调整前的完整运行说成最终文本的一次全量。
网络/进程验证使用独立 namespace，未停止现有服务。Sanitizer 沿用 BrpcLeak.supp，第三方 Conan 库未重新插桩。
未覆盖 TSan、aarch64 实机、多机实网和性能/RSS 压测；未提交、部署、推送或发布。

提交前补充复核：新增历史快照 resources/db/migrations/schema_010.sql 的 CRLF 已统一为仓库规定的 LF，
SQL 逐行内容保持一致。官方命令 python3 scripts/run_tests.py debug --regex '^dcp_scripts_plugin_db_migration_test$'
-- --parallel 1 实际选择并通过 1/1（CTest 2.77 秒），证据为 structure/migration-lf-final。
此前完整选择和 Sanitizer 对应换行调整前的静态资产，最终迁移消费者补充覆盖；其余实现和测试未变。
提交前源码与暂存摘要核对见 structure/commit-source-closure.json。同步修正上下文的静态身份描述及
现行架构中 task_control 归属 task 的旧文字，不涉及生产行为变化。

## 2026-10-21：架构与实现优化

起点 HEAD 为 `23e6d167`，实施开始时工作区干净。完成握手分类与完成权、活动租约、同步准备结果、
Watchdog 维护入口及运维未知值整改，删除 TaskCoordinator 重复期限判断并校正现行文档。
问题、最终维护入口及复杂度取舍见[整改执行记录第 10 节](remediation/business-fact-ownership-review-2026-10-20.md#10-2026-10-21架构与实现优化)。
没有新增 Manager、通用事务框架或依赖；HTTP v4、RPC v12、Proto 和 Model ABI 保持。

验证期间另一任务在同一工作区实施静态 Schema 10→11，曾造成脚本、Schema 与二进制瞬时不一致。
用户选择等待该任务完成后统一复验；这项数据库格式变化不属于本轮整改，相关文件完整保留。
最终检查包含该迁移完成后的共同源码，不用迁移中的失败或早期通过替代最终证据。
独立证据根为 `build/verification/architecture-20261021/`；record.py 保存实际 argv、起止时间、退出码、
HEAD、工作区状态和源码摘要。发现并行迁移后，摘要范围补入 resources/db 与顶层构建、版本合同。

| 实际命令 / 范围 | 结果及证据 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug` 及 `release` | 共同源码正式构建退出 0，32.269/31.016 秒；debug/release-production-stable |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --suite transport --suite platform --suite plugin_framework --suite scripts --suite model --suite fast_acoustic -- --parallel 3` | 最终 105/105，含构建 259.842 秒，CTest 250.32 秒；debug-six-suites-complete |
| 同上 Release，消费者构建 `DCP_BUILD_JOBS=2` | 105/105，CTest 194.63 秒；release-six-suites-stable。随后只有执行实例测试修正退役假设，按同入口 `--regex '^dcp_platform_execution_instance_test$'` 精确重编复验 1/1，10.78 秒；release-handshake-final |
| ASan/UBSan 准确重编 16 个消费者，隔离环境中 CTest `--parallel 2` | 最终 16/16，15.87 秒；asan-build-complete、asan-tests-complete、asan-selection.json、asan-results.xml；覆盖 Source/Relay、流、Compute/Workflow、Runtime/RPC/宿主及任务消费者 |
| `python3 scripts/verify.py format` 的本轮 17 个手写 C++ 文件 | LLVM18 退出 0；format-close、quality-files.json，未扩大到并行任务的 C++ 文件 |
| `python3 scripts/verify.py tidy --mode debug` 的 10 个生产、4 个测试 cpp | 全部实际分析；首轮测试阻断修正后四文件退出 0，最后执行实例测试再单独退出 0；tidy、tidy-tests-final、tidy-instance-final。生产无阻断，提示分类见下 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 及 `build/release` | 共同源码生产禁链、实际头依赖、独立消费者链接及动态库检查通过，34.932/35.265 秒；dependencies-debug/release-stable |
| 最终 Python AST、`git diff --check`、Proto/工具规则/Conan 合同及源码摘要闭合 | 通过；source-closure.json。最终 Debug 全选择、Release 执行实例复验、Sanitizer 与格式检查的实现、测试及静态资产摘要一致；早期记录仅执行实例测试变化，由三配置消费者覆盖。验证后的 README 说明单独登记文档摘要 |

新增行为回归通过正式 ExecutionPublication 的 Source、Relay 两条路径注入容量、超时、内部、连接及非法握手；
核对准确实例摘除、零授权、完成一次、取消与换代及真实排空。插件消费者验证租约移动/覆盖/重复释放/唤醒，
非协作执行和回调尾部占槽、Workflow 等待/恢复/cleanup，以及准备容量拒绝、重复 taskId、放弃和重复执行。
部署精确四组 45+28+18+19 共 110 项先通过，最终集合继续包含真实安装、运维和三种拓扑包消费；
未知值按字段核对，真实 stopped、0、false 与离线可信 PID 不被展示猜测覆盖。

首轮握手夹具误用 protobuf Controller 的双参数 SetFailed，修为 brpc Controller 后编译通过。
一个取消测试曾要求已主动关闭的流仍能交付迟到回复，已分开验证服务端合法编码与客户端保守执行事实；
另一个测试曾要求取消后记录必须保留，正式实现可同步退役，已保留可见终态、最终结果及资源归还断言。
没有延长取消尾部、增加等待/重试或改变生产退役规则来迎合测试。
LLVM18 首轮的 21 个阻断均在测试：optional 检查改为显式控制流，移动测试通过源析构后的信用状态验证所有权，
不读工具无法识别的移后对象；未新增抑制。失败日志全部保留，不计为通过。

迁移中两模式各选 104 项，只有 102/104、98/104；迁移稳定后 Debug 曾为 104/105，唯一失败是上述退役假设。
Release 的完整 105 项与最终单消费者复验共同组成最终证据，不声称一次完整运行覆盖其后的测试源码调整。
生产静态提示共 41 条：规模/复杂度 10、命名/初始化 15、按值拥有 11、已判定 optional 转换 2、
枚举分支同体 1、bthread 所有权交接的 release 返回值 2。测试提示共 114 条，主要为回调按值持有和 GTest 宏复杂度；
分类清单为 tidy-production-warnings.json、tidy-tests-warnings.json。不为消除指标机械拆分或关闭门禁。

网络/进程验证使用独立 user/network namespace、UID 1000、全零 capabilities 和短 TMPDIR，不停止现有服务。
Sanitizer 沿用 BrpcLeak.supp，ASAN 开启 detect_leaks/halt_on_error/strict_string_checks，UBSAN 开启
halt_on_error/print_stacktrace；没有新增 DCP 豁免，第三方 Conan 库未重新插桩。
未覆盖 TSan、aarch64 实机、多机实网、性能/RSS 压测；未提交、推送、发布或部署到现有环境。

## 2026-10-21：静态身份与发布版本职责收敛

目标是由 `plugin` 维护身份、加载 adapter、目录组合键和稳定外部包名，`plugin_release` 仅维护
`plugin_id + version`；删除发布表的外部名称和重复外部版本。静态库升级为 Schema 11。
修改覆盖 SQL 基线和生成器、登记工具、C++ 身份解析、Model 摘要、导入提交复核、显式迁移及直接消费者。
不修改 HTTP v4、RPC v12、Model ABI 或任务执行合同，不操作现有部署数据库，不提交；保留其它在途改动。

阶段完成：表结构与预置 SQL、先身份后版本的同快照查询、历史迁移规则冻结与无损转换、相关消费者同步。
验收要求同一身份支持多个版本；同类型同包名跨身份即使版本不同也拒绝；导入不改库，目录变化时不留下半导入。
旧库一身份多包名、无包名、内外版本文本不同或旧字段损坏时拒绝迁移；预检不改原库，成功迁移保留备份和权限。

本轮证据目录为 `build/verification/plugin-identity-schema11-20261021/`；初始状态和改动补丁保存在
`initial-status.txt`、`initial-worktree.patch`。构建与测试使用当前源码，不复用历史结果。

| 实际命令 / 范围 | 结果及证据 |
|---|---|
| `DCP_OFFLINE=1 DCP_BUILD_JOBS=3 bash scripts/build.sh debug` 及 `release` | 两模式正式程序通过；`build-debug.log`、`build-release.log` |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --regex '^(dcp_scripts_.*\|dcp_model_.*\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 非空选择 23 项，首轮 22/23；`selection-debug.txt`、`tests-debug.log`。唯一未通过的完整包消费者单独复验见下 |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --regex '^dcp_scripts_component_packages_test$' -- --parallel 1` | 最终 1/1 通过，CTest 151.10 秒；与其余 22 项共同覆盖完整 23 项选择。真实 SQL 初始化、Model 自动导入/执行、三拓扑、多实例及卸载/重装流程通过；`tests-debug-component-final.log` |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --regex '^(dcp_model_.*\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 5/5，CTest 4.34 秒；`selection-release.txt`、`tests-release.log` |
| `python3 test/scripts/test_generate_plugin_db.py`、`test_migrate_plugin_db.py`、`test_package_install.py` | 45/45、12/12、103/103；`catalog-tests.log`、`migration.log`、`package-install.log` |
| `python3 scripts/generate_plugin_catalog.py --check` | 14 条预置 Model 的 SQL 与显式权威 JSON 一致；`catalog-check.log` |
| `python3 scripts/verify.py format` 精确六个手写 C++ 文件；`tidy --mode debug` 精确 Resolver、ModelMain、FastAcousticMain | LLVM18 通过；`format.log`、`tidy.log`。六条唯一提示为既有 API 头命名/初始化和已判定成功的 optional 值返回，未新增抑制 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、实际头依赖、独立消费者链接及动态库检查通过；`dependencies-debug.log` |
| 十个修改 Python 的 AST、相关范围 `git diff --check`、21 个实现/测试文件的 SHA256 闭包检查 | 通过；`diff-check.log`、`source-snapshot.json`、`source-closure.json` |

首轮完整包消费者残留静态库版本 10 断言，改为 11 后继续发现未知模型错误的旧文本断言；
新实现已按先身份后版本报告身份缺失，同步端到端断言后复验，不放宽生产校验。
首轮失败保存在 `tests-debug.log`、`tests-debug-component-old-diagnostic.log`，不计为通过。
其余 22 项消费者及 Release 五项之后未修改对应生产源码；后续仅修改完整包消费链中的两处测试断言。

网络/进程测试使用独立 user/network namespace，保留 UID 1000，开启回环后撤销 capabilities；
安装、命令入口、静态库及算法进程均位于测试临时目录。静态 Schema 11 与运维投影格式 11 是独立版本域。
未执行全仓测试、Sanitizer、aarch64 实机、多机实网或生产部署；生命周期和协议实现不属于本轮变更。

## 2026-10-20：业务事实归属八组整改

本轮在 HEAD d34f94a0 及已有 Model/部署/文档未提交改动上实施，保留原改动。
方案与逐项证据见[业务事实归属整改记录](remediation/business-fact-ownership-review-2026-10-20.md#9-整改执行记录)。
验证期间，并行 Model 任务提交了 498d99de（预置 SQL 目录并自动匹配模型身份），当前 HEAD 因此推进；本任务未创建提交。本轮最终源码摘要与通过检查时一致，工作区保留本轮整改变更。
不复用历史验证结果；独立证据根为 build/verification/fact-ownership-20261020，record.py 保存完整 argv、
起止时间、退出码、HEAD、工作区状态及执行前源码摘要。

实际实现：Job 互斥阶段与完整完成证据；所选 EnabledOperation 沿预留/绑定/执行链完整交付；
Task/执行节点/插件 Request 共享或拥有同源 assignment；查询不回写进度；
Workflow 共享 session/input 不重复决策；两个 SelectedOperation 消费者使用同一规则；
Platform/FastAcoustic 单次配置快照；运维投影格式 11 的单操作来源与 published/effective/NULL 语义。

| 实际命令/范围 | 结果及证据 |
|---|---|
| DCP_BUILD_JOBS=3 DCP_OFFLINE=1 bash scripts/build.sh debug / release；最终 -j1 同入口重链接 | 两模式正式程序通过，初次 79.791/79.190 秒，冻结后 47.128/45.246 秒；*-production* |
| DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --suite all -- --parallel 3 | 115/115；含消费者构建 344.488 秒，CTest 245.05 秒；debug-all |
| DCP_BUILD_JOBS=2 python3 scripts/run_tests.py release --suite all -- --parallel 3 | 115/115；含消费者构建 333.220 秒，CTest 192.20 秒；release-all |
| Debug 四个投影/目录/真实子握手/读取脚本最终消费者；两模式最后 Request 收口后的 11 个消费者 | 4/4、11/11、11/11；包含重编、真实根/子和四种 nested 拓扑；debug-final-recheck、debug/release-runtime-final |
| 重编现有 build/fast-acoustic-asan 的准确消费者，再运行 28 项 | ASan/UBSan 28/28，CTest 19.43 秒；asan-build-resume、asan-tests、asan-results.xml；清单见 asan-targets.json 与 asan-build-targets.json |
| python3 scripts/verify.py format 的 59 个实际涉及手写 C++ 文件；tidy --mode debug 的 20 个生产 cpp | LLVM18 退出 0；66 条唯一提示已分类；format、tidy-production、tidy-warnings.json |
| python3 scripts/ci/check-target-dependencies.py --build-dir build/debug 及 build/release | 两模式实际禁链、头闭包、独立消费者链接与动态库检查通过；dependencies-debug/release |
| 最终正式 Platform + FastAcoustic 登记 + process_control.runtime_rows 读取 | 真实 v11 writer/reader 联通，发布与实际容量来源明确，未报告队列为 NULL；writer-reader-production-final |
| 两个修改 Python 的 AST、git diff --check、公共/内部 Proto 对照、最终代码漂移检查 | 通过；10 个 Proto 与 HEAD 字节相同，最终检查后代码无漂移；source-closure.json |

新增回归验证 Publishing 已知 MayContinue/NotStarted/Unspecified 在取消、停止、期限清扫、存储失败中保留；
成功摘要完整且不能被替换；Job 查询只读；精确实例完整操作、冻结绑定错配拒绝/查询投影、原代信用与无分配退役；
准备不 Claim、不同操作 IO/编码、65 会话共享准入、两种真实握手消费者的五类非法线上合同；
配置 reader 建立后替换文件仍使用同一快照；published=8/effective=2、禁用 IO/实际队列未知、
WAL 读事务快照与含 NUL 标记库保护。既有文件发布、TTL/读取租约、零字节捕获、真实退出和确认回归继续通过。

初次 ASan 辅助脚本把脚本测试名当作 CMake 目标，尚未编译即失败；已改用正式 DCP_BUILD_TARGETS 映射。
随后构建在消息到达时中断，恢复后完成；只把成功构建与 28 项实际运行计为通过。
联通探针初次漏登记 builtin 发布而失败，补用正式 inspect/register_release 建立临时库后通过；
未修改生产身份拒绝规则。相关失败日志保留，没有将失败或未编译的测试当作通过。

最终阶段有一次 PluginRuntime.cpp 的 assignment 收口，发生在全量选择之后，因此用两模式各 11 项复验补充；
Debug 的投影/读事务/标记补充以另四项复验覆盖。全量加必要复验组成最终证据，不宣称一次全量运行覆盖后续源码。
正式程序最后也按同一冻结源码重新链接。

静态提示分为：复杂度/规模 17、命名/初始化/声明参数名 27、按值拥有或无效移动 20、bthread 启动后 unique_ptr::release 的所有权交接提示 2。
保留必要拥有与排空语义，不机械拆类、改命名或降低门禁，没有新增抑制。
Sanitizer 开启 ASAN detect_leaks/halt_on_error/strict_string_checks、UBSAN halt_on_error/print_stacktrace，
仅沿用既有 BrpcLeak.supp 上游精确抑制；Conan 第三方库未重新插桩。

网络/进程验证使用独立 user/network namespace、UID1000、零 capabilities 与独立短 TMPDIR；
真实探针只使用临时静态库/载荷/结果目录并停止自己的进程，不操作原有服务。
未覆盖 TSan、aarch64 实机、多机实网、性能/RSS 压测；无部署、发布、推送或提交。


## 2026-10-20：Model 预置 SQL 与自动身份绑定

本轮目标是部署只从 SQL 初始化静态目录，模型导入从实际包匹配身份，取消 Model 实例 YAML 和手工 plugin_id。
涉及 Model 包读取、静态身份解析、安装/导入事务、进程装配、打包以及直接消费者；保留工作区其它在途改动。
不修改 Schema 10 表结构、HTTP v4、RPC v12、Model 两种 ABI、任务执行和停止合同，不提交或部署到现有环境。
外部类型、名称和版本只有唯一匹配才接纳；Model 导入不新增或改写发布，目录 ID 仍由静态库提供。

阶段已完成：预置 SQL 与事务初始化、必填类型及唯一匹配、无 YAML 多实例装配、运维/开发/容器调用者同步、统一验收。
CLI 兼容性变化为 Model 不再接受 config、describe_config、plugin_id；Acoustic 的 YAML 启动方式保持。
每个实际导入名对应运行实例，安装状态 model_ports 记录自动分配的本机端口，不保存模型身份副本。
端口分配避开已配置而未运行的 Platform/Acoustic 监听；关闭 HTTP 的 execution 节点不保留 0 端口。

证据目录：`build/verification/model-catalog-sql-20261020/`。最终代码验证后仅补充本节记录。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `DCP_OFFLINE=1 DCP_BUILD_JOBS=3 bash scripts/build.sh debug` 及 `release` | 两模式生产程序通过；`build-debug.log`、`build-release.log`。新增声学监听描述后 Debug 精确重编通过，见 `build-acoustic-final.log` |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --regex '^(dcp_scripts_.*\|dcp_model_.*\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 最终非空选择 22/22，CTest 203.70 秒；`selection-debug.txt`、`tests-debug-final.log`。覆盖全部 17 个脚本目标、4 个 Model 目标和身份解析器 |
| 完整包消费（上述 CTest 内） | 真实 SQL 初始化、未知模型零半导入、DB 字节保持、自动身份导入与执行、多模型独立端口、组件卸载/重装、节点地址/角色变更、整套卸载与复装通过；未创建 Model YAML |
| `python3 scripts/generate_plugin_catalog.py --check` | 14 条目录身份及发布的预置 SQL 与显式 JSON 源一致；生成工具的多源、冲突、引号、失败及选择范围由 plugin_db 脚本测试覆盖 |
| `python3 scripts/verify.py tidy --mode debug` 精确选择 ModelMain、ModelPackage、PluginIdentityResolver、FastAcousticMain | 通过；`tidy.log`。保留既有头命名/初始化提示及已判定成功的 optional 直接值返回提示，不新增抑制 |
| LLVM18 对本次 10 个 C++ 手写文件的格式检查、相关范围 `git diff --check`、三个启动脚本 `bash -n` | 通过；其它在途修改未纳入本次格式调整 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、实际头依赖、独立测试链接及动态库检查通过；`dependencies-debug.log` |

首轮统一测试为 20/22；旧开发启动器测试仍传 Model YAML，真实包消费者内的旧端到端脚本仍先 inspect 后登记。
同步这些调用者及预置数据库夹具后重新执行完整选择取得 22/22，不把首轮失败算作通过。
网络与进程验证由 `run-debug.sh` 创建独立 user/net namespace，保留 UID 1000，启用回环后撤销 capabilities；
安装、命令入口和算法进程只作用于测试临时目录。未执行 Release 测试全套、Sanitizer、ARM 实机或生产环境部署。

## 2026-10-20：插件实体与发布模型整改验证

本轮基线为 afd38b72，启动时工作区干净；范围包括公共合同、v12 Codec、Platform 消费者、插件框架及两个正式插件。
实现与目录见[本轮方案](remediation/platform-plugins-architecture-reorganization-2026-10-20.md#插件实体与发布模型整改本轮执行)。
证据独立保存在 build/verification/plugin-object-redesign-20261020；JSON 记录实际命令、起止时间、退出码与选择时的源码摘要。
不复用前轮通过结论。以下同时保留初次失败及修正后的通过证据。

- Debug/Release 生产程序编译通过；Debug 首轮缺少 PluginRegistration 直接头，修正后增量构建通过。
- 插件相关正式入口首轮 23/24；唯一失败为 Model CLI 的详细覆盖诊断被简化，已恢复原字段及两个数值。
- Debug 全量首轮完成 115 个目标，107 通过、8 失败。五项是迁移夹具漏填原发布上限，已显式补齐；
  一项是上述 CLI 旧二进制；watchdog 和 package_install 两项因本次验证 TMPDIR 过长触发 AF_UNIX 路径限制。
  修正只作用于夹具、诊断和验证环境，不降低生产合同校验。
- Release 首轮全量在消费者编译阶段因新增 std::reverse 回归缺少 algorithm 头失败，已补齐；
  该次未进入运行测试，不计为测试通过。
- 首轮 LLVM18 分析在公共头并发改写期间报告空字符读取；磁盘实际文件与生产源码全量检查均无 NUL。
  已冻结源码重新分析，不把首轮带阻断输出当作通过。
- LLVM18 对本轮现存改动/新增的 101 个手写 C++ 文件格式检查通过；不扩大到全仓格式整改。

新增完整行为回归覆盖：发布上限与实际容量分离、完整合同与启用子集一致、同版不同 profile、空展示名、
queue=0 保留非零字节字段、发现顺序兼容、初始化 false/throw 的无 Runtime 清理、超时后完整 Plugin 保活、
首次停止期限、干净重启创建新实体，以及父操作 IO 较小时通过真实 Workflow 流接管较大子结果。
v12 的 definition.limits 仍是发布上限，actual active/session 和启用 IO 分别使用原字段；Proto 没有改动。

| 最终检查与实际范围 | 结果及证据 |
|---|---|
| DCP_BUILD_JOBS=3 ./scripts/build.sh debug / release，Debug 随后 cmake --build 增量修复 | 两模式生产通过；debug-production-initial/recheck、release-production 日志与 JSON |
| Debug 全量正式入口及最终消费者重编 | 首轮 107/115；冻结后全部测试消费者及两个目录基准编译通过；debug-all、debug-consumers-final |
| Debug 正式入口按 regex 选择原 8 个失败项与 5 个新增/相关目标 | 13/13 通过，CTest 33.00 秒；覆盖 package_install/watchdog/CLI、五个夹具目标、Host/Runtime、发现顺序、Codec 与声学；debug-final-recheck |
| Release 正式入口 --suite all 及定向修正 | 全量 114/115，唯一剩余为广告比较夹具；修正为完整预期广告，相关两目标 2/2 通过，CTest 2.63 秒；release-all-final、release-final-recheck |
| ASan/UBSan 38 个精确消费者 | 首轮 36/38；修正广告断言与日志测试后台借用后，两目标 2/2 通过，CTest 6.75 秒；asan-targets、asan-build-final、asan-tests、asan-last-consumers、asan-final-recheck |
| ASan 日志捕获时序重复 | 20/20 轮通过；asan-logger-repeat |
| 两模式 check-target-dependencies.py --build-dir build/<mode> | 实际依赖、未编译头、独立值消费者链接与动态库禁链通过；debug-dependencies、release-dependencies |
| LLVM 18 对全部 28 个变动生产 cpp 分析 | 冻结源码后退出 0；tidy-production-final。提示分类 50 条见 tidy-warnings.json |
| LLVM 18 格式与 diff | 101 个现存手写文件通过；最终 diff 检查通过，见 quality-final |

Debug、Release 的全部 115 个目标均取得通过结果，明确是全量运行加失败项定向复验，不宣称某次完整运行直接 115/115。
ASan 的 38 个目标同样按首轮与两项复验合并覆盖，不用旧二进制或空选择冒充通过。
新增共享缓存回归在 HostLifecycle 中通过真实 Workflow/TaskStream 接收大于父 IO 的子结果，三配置均通过。

ASan/UBSan 使用原 build/fast-acoustic-asan 配置，地址与未定义行为检查、泄漏和 halt_on_error 保持开启；
只使用既有 test/sanitizers/BrpcLeak.supp，没有增加抑制。Conan 第三方库未重新插桩。
日志捕获的 stack-use-after-return 属于测试观察资源寿命：临时 ostream 被后台快照日志借用，
现在所有出口先证明后台排空再恢复日志器，读取日志也在排空之后；没有通过静默禁用检查规避。
其余 50 条提示已分类：旧复杂度/按值拥有参数/初始化及命名建议不机械整改；
新增 Plugin 的 const 私有成员遵循仓库 m_ 命名；optional 的已判定值转回可选字段与 bthread 成功启动后的 unique_ptr::release
均保留原明确行为，不引入包装或改变所有权交付。

网络/进程验证使用 UID 1000、全零 capabilities 和独立网络命名空间；TMPDIR 使用 /tmp 下独立短路径，避开 Unix socket 长度限制。
未覆盖 TSan、aarch64 实机、多机实网、性能压测和进程 RSS 硬上限。未部署或发布；
安装与进程测试只作用于专用临时目录。

## 2026-10-20：整体架构重审后的执行验证

基线仍为90fb241a，本轮在已有未提交架构改动上继续整改，保留起点清单与文件摘要。
完整方案、九张架构图和新目录归属见[架构整改方案](remediation/platform-plugins-architecture-reorganization-2026-10-20.md)。
此前五个Control包装和PluginNodeConnection已撤销；本轮验证覆盖完整根用例、正式发布、跨角色接线和插件有效配置，
没有改动HTTP v4、RPC v12、Model ABI、BTL1或数据库合同，未提交、推送或部署。

| 实际命令或检查 | 结果与证据 |
|---|---|
| DCP_BUILD_JOBS=3 ./scripts/build.sh debug及release | 两模式生产构建通过；debug-build.log、release-build.log |
| DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --suite all -- --parallel 3 | 115/115，退出0；含消费者构建360.287秒，CTest 287.27秒；debug-all-final.log/json |
| 同上release --suite all | 115/115，退出0；含消费者构建276.48秒，CTest 217.51秒；release-all.log/json |
| ASan/UBSan配置、重新编译35个精确生命周期消费者及ctest | 35/35，退出0，CTest 48.54秒；asan-configure、asan-build-recheck、asan-build-supplement、asan-tests日志/JSON/XML |
| LLVM18 clang-format --dry-run --Werror及git diff --check | 109个当前涉及手写文件通过，diff检查通过；quality-final.json及对应日志 |
| python3 scripts/ci/check-target-dependencies.py --build-dir build/debug及build/release；python3 test/scripts/test_target_dependencies.py | 两模式实际生产图、对象/头闭包/链接及动态库检查通过；40项守卫正反例通过；dependencies-*.log、debug-all-final中的脚本测试 |
| python3 scripts/verify.py tidy --mode debug（精确30个生产cpp） | 完整覆盖30/30，首轮唯一HTTP可选值访问阻断修正后单文件复验退出0；55条提示级告警保留分类；tidy.log/json、tidy-http-recheck.log/json |
| 最终HTTP编码读取调整后的官方精确复验 | Debug 3/3、Release 3/3、ASan/UBSan 3/3，均退出0；各自的http-recheck.log/json |
| 公共/内部Proto对照 | 唯一Proto迁移为job→task，task_control_v12.proto与HEAD原文件逐字节相同；protocol-compatibility.json |

证据根为build/verification/architecture-redesign-20261020/，不复用前轮architecture-reorganization的通过结论。
最初旧Model/PluginExecution测试构造接口编译失败、新增Job广告UUID与HTTP5字节配置夹具失败均保留原日志；
修正后重新构建消费者并通过完整测试，不把旧二进制或失败选择算作通过。
全量回归后，静态检查要求消除HTTP对成功结果可选元数据的未检查访问；现改为读取已由JobRegistry验证的冻结输出编码。
没有新增状态或重复校验，错误编码仍在Registry拒绝；最终三种配置分别精确复验api_service、job_registry与execution_outcome_flow。
其余29个静态分析编译单元和不受影响测试未重复执行。本轮新增验证覆盖：根输入与结果原字节、等待前一次预算移交、合同失败、断连/成功竞争、取消异常逐目的地隔离、
未知退出仍占信用、通知完整构造后接线和运行中拒绝重配、禁用Workflow不要求连接、退出报告阻塞时作者资源不提前排空。

网络测试使用独立user/network namespace、原UID1000与零capabilities、独立TMPDIR，不操作用户现有服务。
Sanitizer启用ASan detect_leaks/halt_on_error/strict_string_checks及UBSan halt_on_error/print_stacktrace；
仅沿用test/sanitizers/BrpcLeak.supp，未增加DCP抑制，Conan第三方依赖未重新插桩。
未执行TSan、ARM实机、性能/RSS压力验证或生产部署；此次结论限于已列构建、行为回归、静态依赖和定向Sanitizer范围。


## 2026-10-20：UUID 可用性与八项整改的异常收尾补充

前一轮八项整改后，故障注入发现 Workflow 在第二次 UUID 生成失败时跳过批次收尾，
首子调用仍在途却留下 waiting=1、未取消且父结果未保留执行可能继续事实。
另有节点流发起前异常误标 MayContinue、子任务 UUID 故障误报参数错误，以及存储失败接口泄漏随机源异常。
用户随后明确要求避免正常运行期的标识生成失败，因此将根因修复调整为充分播种、熵源回退与持续生成，
不再为每个 UUID 引入系统随机读取，也不新增“无法建立结果文件身份”这类存储业务失败。
本节目标是保障已初始化生成器的运行期可用性并补齐派发异常收尾，不能以此前全套通过代替本节验收。

修改范围为 UUID、WorkflowRuntime、NodeExecutionClient 及任务协调和载荷的直接消费者回归。
UUID 的随机策略调整为进程充分根种子、getrandom 到 /dev/urandom 回退及线程状态派生；
撤回文件预留、载荷接收、子任务准备中专为随机源故障新增的分支。
identity 仅新增对既有 header-only `dcp::file` 的私有依赖，用于回退设备 FD 的 RAII；不增加第三方依赖。
不改变 HTTP v4/RPC v12、UUID 格式或容量，不扩大到既有同步控制 getter 的异常隔离。
阶段依次为故障回归与分域修复、统一异常/资源边界复核、Debug/Release 相关消费者及定向 Sanitizer 验收。
风险在于把未知执行误判为未开始或改变输入错误分类；验收要求派发前失败不占执行信用，
派发后未知仍保留可能继续，批次失败取消在途子调用并恢复等待计数，熵源临时故障下文件和任务身份仍可生成且资源正常释放，
深度超限仍保持原输入错误。首次初始化时全部熵源不可用属于明确启动失败，内存或系统资源耗尽不作绝不失败承诺。

| 行为维护入口 | 最终合同及回归 |
|---|---|
| Uuid.cpp | 32 字节根种子完整读取后才发布；getrandom 失败或返回 0 后从设备完整重读，两个入口及设备打开均处理 EINTR，读取支持短读。4 个独立线程安全子进程测试覆盖主源回退、双源初次失败/重试、预热后 8 个新线程和 fork 派生 |
| FileStore / PayloadReceiver | 两处生产实现保持原样，不新增身份生成失败分支；PayloadTest 的两个新回归在预热后禁用系统熵，仍完成真实文件写入/提交/读取/释放，并核对全部存储计数归零 |
| TaskCoordinator | 撤回针对 UUID 的局部异常分支；新原生线程在全部熵源禁用后仍能准备子任务，检查规范身份、记录及信用增长/归还，四种 nested 拓扑继续验证深度超限原有 400 |
| WorkflowRuntime | 身份构造留在单子调用 try 内；熵源禁用后继续派发，标准及未知派发异常分别取消在途子调用、恢复 waiting/activity、保留 MayContinue，并接受迟到重复回调至捕获释放后排空 |
| NodeExecutionClient | 在调用 Channel::CallMethod 前失败为 Internal/NotStarted，调用后的异常仍保守保留 MayContinue。回归覆盖 lookup/install 两次谓词检查的标准/未知异常、根发布一次通知和已发布但应答不确定的负例；诊断构造失败只清空文本，不覆盖执行事实 |

证据目录为 `build/verification/exception-closure-20261020/`，record.py 保存完整 argv、退出码、耗时和日志；
validate.py 只编排已有正式入口和精确消费者选择。initial-* 是设计调整前的中间结果，不作为当前实现通过证据。
最初 tidy 检出两处新增空 catch，已改为明确清空未完成诊断；最终不增加抑制、不降级门禁。

| 实际命令 / 范围 | 结果 |
|---|---|
| `DCP_BUILD_JOBS=3 DCP_OFFLINE=1 bash scripts/build.sh debug` | 三个正式程序通过，73.70 秒；build-debug.json/log |
| 同入口 `release` | 三个正式程序通过，74.19 秒；build-release.json/log |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --regex <validate.py 中的精确 24 消费者> -- --parallel 3` | 24/24，通过含编译 47.70 秒，CTest 11.63 秒；debug.json/log |
| `DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --suite all -- --parallel 3` | 112/112，通过含编译 297.55 秒，CTest 194.89 秒；release-all.json/log |
| 重建 build/fast-acoustic-asan 的 UUID、Payload、TaskStream、Workflow、NodeExecutionClient、TaskCoordinator 六目标，执行同一精确选择 | ASan/UBSan 6/6，通过 3.98 秒，重建 151.11 秒；asan-build、asan-tests.json/log |
| `python3 scripts/verify.py tidy --mode debug`：Uuid、NodeExecutionClient、TaskCoordinator、WorkflowRuntime | 通过，71.73 秒；tidy.json/log，保留既有命名和复杂度提示，无 error |
| 全部改动 C++ 的 `clang-format-18 --dry-run --Werror`；`git diff --check` | 通过；format、diff-check.json/log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 及对应 build/release | 两模式均通过，40.82/41.72 秒；dependencies-debug、dependencies-release.json/log |

网络测试使用独立 user/network namespace，映射原 UID、开启回环后撤销额外 capabilities，不操作现有服务。
ASan 启用 detect_leaks/halt_on_error/strict_string_checks，UBSan 启用 halt_on_error/print_stacktrace，
仅沿用仓库既有 BrpcLeak.supp 的 brpc::Server::StartInternal 精确规则，实际两进程匹配 15/17 项、1320/1496 字节；
没有新增 DCP 抑制，第三方 Conan 库未重新插桩。

边界：根种子的 256 位来自真实系统熵，pid/序号/时钟只作状态域分离；PRNG 不提供安全凭证保证。
根种子初始化完成后的普通 fork 已实际回归，不支持初始化中并发 fork；EINTR/短读由实现复核，未动态注入。
线程及父子状态回归不等于统计无碰撞证明。未执行 TSan、ARM 实机、RSS/性能压测、生产部署或云端 Actions。
验证完成时尚未提交、推送或部署；最终验证完成后仅补充本节记录，没有继续修改生产代码。

## 2026-10-20：整体审查八项整改

本节保留首次整改实现和当时验证快照；UUID 的后续可用性设计与最新验收以前节为准。

实施基线 `1f08d508`，在当前检出修复上一轮明确列出的八项；开始时工作区干净。
目标是取消及时收敛、控制换代后安全回收、失败事实完整、显式输入早失败以及当前代次资源有界。
不修改另列的 DNS 标签首尾连字符和 console 日志策略，不增加依赖、不改变 HTTP v4/RPC v12、
BTL1、Model ABI、数学公式或既有容量。未提交、推送或部署。

阶段为分域实施与最小回归、统一接口/所有权和现行文档复核、Debug/Release 消费者及定向 Sanitizer 验收。
architecture/reference 与模块 README 已同步；取消和换代仍以真实执行、通信及确认事实为边界，不能提前归还未知执行信用。

| 项目 | 最终行为与维护入口 | 回归验收 |
|---|---|---|
| 1：取消准备中的子请求 | TaskCoordinator 统一复核父任务/requestId，提交取消时唤醒等待；等待与最终准入返回 Cancelled，不创建新任务 | TaskCoordinatorTest 的等待中取消、先取消/重复取消及其他请求可派发；四种 nested 拓扑保留深度超限的原 400/invalid_argument |
| 2：控制换代回收 | NodeExecutionService 独立记录可信控制代次退役；仍需真实执行/传输排空、插件主动退出和结果确认或取消收口，进入既有有界回执缓存后回收 | 新控制下旧 ACK 永远拒绝仍能 Stop；未知执行保留信用；结果确认/插件报告缺一、空身份、旧采样跨新任务接纳等负例 |
| 3：工作流失败事实 | WorkflowRuntime 在全部异常和结果大小规范化之后合并已知子执行可能继续事实 | 普通失败、标准异常、未知异常、超大成功转失败，分别覆盖子事实 true/false |
| 4：声学衰减单位 | 受控 ValidateInput 拒绝显式未知或非字符串 SSP.AttnUnit，缺失默认不变；不改原核数学计算 | 六种合法单位、无附加损耗/Thorp/Franc_Garr、未知/空串/类型错误与缺失字段 |
| 5：广告复制前限长 | ExecutionCodec 在复制广告字段前检查既有合同长度，先检查实例身份/名称/端点；线上端点最多 259 字节 | 八类字段超限时解码即拒绝，各上限可接纳；超长前导零端口拒绝。仅覆盖实例广告，不扩大为全部 codec 字符串校验 |
| 6：UUID 随机源 | 每次直接用 Linux SYS_getrandom 取得 16 字节，仅固定 v4/variant 六位；EINTR 重试、短读累计、失败抛错，无低熵回退 | 规范格式/版本；死亡测试子进程先真实生成，再用 seccomp 强制随机系统调用 EIO，后续调用必须失败，父进程仍能生成 |
| 7：迟到通道缓存 | ControlRuntime 装配实时节点谓词；NodeExecutionClient 在查找与锁外初始化后的安装阶段复核，退役目标只临时持有 | 清理后迟到获取、初始化期间退役、目录已失效但通知未到、借用保活与旧失败不能删新代 |
| 8：CI 分支覆盖 | push 和 pull_request 目标同时包含 main、数字及 v 后接数字的版本分支，coverage 仍仅 main push | 本地解析真实 workflow，两个事件各五个正例、三个反例；未触发云端 Actions |

证据根为 `build/verification/review-eight-20261020/`。record.py 保存真实 argv、退出码、耗时和日志；
各域初始用例与审查探针仍保留于 `build/review-20261020/`，不作为正式注册测试集合。

| 实际命令或范围 | 结果与证据 |
|---|---|
| `DCP_BUILD_JOBS=4 DCP_OFFLINE=1 bash scripts/build.sh debug` | 三个正式程序通过，34.55 秒；debug-build.json/log |
| `DCP_BUILD_JOBS=4 python3 scripts/run_tests.py debug -- --parallel 3` | 全部 112 项首轮 108 通过、4 个 nested 失败；含编译 297.68 秒，CTest 249.87 秒；debug-tests.json/log |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py debug --regex '^(dcp_platform_nested_(same_instance\|cross_plugin\|remote\|combined_remote)_test\|dcp_platform_job_(task_coordinator\|node_execution_client)_test\|dcp_infra_uuid_test)$' -- --parallel 3` | 修正后受影响 7/7 通过，含重编 7.59 秒；debug-recheck.json/log。没有将首轮写为一次 112/112 |
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh release` | 三个正式程序通过，73.13 秒；release-build.json/log |
| `DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release -- --parallel 3` | 最终 112/112，通过含编译 252.38 秒，CTest 186.67 秒；release-tests.json/log |
| 现有 build/fast-acoustic-asan，重建并执行 UUID、codec、NodeExecutionClient、TaskCoordinator、NodeExecutionService、Workflow、声学 core、combined lifecycle | ASan/UBSan 8/8，通过 25.05 秒；asan-build、asan-rebuild、asan-tests.json/log；目标与精确正则见 JSON |
| `python3 scripts/verify.py tidy --mode debug`，七个修改的自有生产编译单元；最终调整的 Uuid/NodeExecutionClient/TaskCoordinator 三单元再查 | 均退出 0，保留既有命名、复杂度等提示，不降级门禁；tidy、tidy-final.json/log，完整选择见 tidy-files.json。原核维护副本另经格式、构建及行为回归 |
| 全部改动 C++ 的 clang-format-18；`python3 scripts/verify.py output`；CI 分支正反例；`git diff --check` | 通过；format-fixed、output、ci-branches.json/log。最终 include 排序曾触发格式错误，已按工具修正，format-final 保留该次失败 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 与对应 build/release | 两模式生产禁链、源码/头闭包、独立测试链接和动态库检查通过；dependencies-debug、dependencies-release.json/log |

首轮四个 nested 失败来自把 AdmitChild 所有失败直接映射为领域失败，导致深度超限从 400 变成 503。
已恢复该分支原有参数错误映射；同锁最终取消复核和等待唤醒保留，因此请求取消仍返回 Cancelled。
修正后精确重编四个拓扑及任务协调等消费者；其余已通过 Debug 项不因该局部错误映射复原机械重跑。
Release 全套与 ASan/UBSan 使用修正后的实现。最后只有 include 排序按格式工具归一化，不改变行为。

完整测试使用独立 user/network namespace，映射原 UID，配置回环后撤销额外 capabilities，安装只在测试临时根执行。
ASan 保持 detect_leaks=1、halt_on_error=1，UBSan 保持 halt_on_error=1；仅使用原有 BrpcLeak.supp 的
brpc::Server::StartInternal 精确规则，两个进程实际匹配 17/12 项，共 1496/1056 字节，未新增 DCP 抑制。
Conan 依赖未重新插桩，不能据此宣称 brpc/bthread 的完整并发覆盖。

边界：广告修复避免 protobuf 到业务对象的第二份超长字符串，未降低 512 MiB 框架解析上限，也不限制首次 protobuf 分配。
控制换代以可控会话/状态端口故障注入验收，不声称跨机器真实宕机验收。UUID 的 EINTR/短读由实现复核，未动态注入；
没有用少量 UUID 去重断言无碰撞。未运行 TSan、ARM 实机、生产部署、性能/RSS 压测或云端 Actions。

## 2026-10-20：证据驱动质量优化（四项局部改进）

基线 `87acf9c7e0b957a6af17d8e66a6aca9a6a53c8d4`，在
`build/quality-20261020` 隔离工作树、`codex/quality-20261020` 分支实施；原检出保持干净且 HEAD 未变。
先核对 architecture、模块职责、正文所有权、文件提交/回滚及部署构建数据流，
再按缺陷确定性、维护收益、验证成本和修改风险逐项选择。只实施四项边界或工具缺陷；
未调整公共 C++ 接口、HTTP/RPC、持久化格式、数值算法或异步生命周期。

| 项目 | Before：实际证据 | After：收益与修改文件 | 对应回归 |
|---|---|---|---|
| Q01 / P2：安装状态错误处理 | 集合查找/去重先于元素类型检查；JSON 数组、对象导致六处 TypeError，超出 CLI 的预期错误处理 | deployment_state.py 先验证类型再查重；损坏状态统一报 ValueError，拒绝写入保持原文件 | test_deployment_control.py：14组畸形值、重复和非法名称，同时验证 load/save 与原文件保持；所在消费者25例通过 |
| Q02 / P2：包内 RPATH 检查 | 真实 ELF 的空搜索段、$ORIGINevil、$ORIGIN_SUFFIX 等六组输入被放过 | package.py 在原判断处识别完整 ORIGIN token，并拒绝空段；避免工作目录参与依赖搜索 | test_package_install.py：13组真实 cc/readelf 输入，包含合法花括号与后缀；所在消费者91例通过 |
| Q03 / P2：消费者构建并行 | run_tests.py 无条件使用 nproc，显式 DCP_BUILD_JOBS 被忽略 | run_tests.py 与 build.sh 共用既有并行限制；非法值在编译前失败，默认值、列表及 CTest 并行保持原语义；reference 同步说明 | test_run_tests_suites.py：显式值、七个非法值、空值、列表可用及既有选择/失败传播；所在消费者19例通过 |
| Q04 / P2：恢复缓存的摘要关联 | sha256sum -c 校验摘要记录的文件，Conan 却恢复参数指定文件；已复现移位误拒和损坏目标被放过 | build.sh 始终计算指定归档的 SHA-256，与唯一期望摘要比较；reference 同步说明移位与拒绝规则 | test_build_delivery.py：移位且含空格的路径、目标损坏、畸形/多个摘要及恢复前无 Conan/CMake 调用；所在消费者31例通过 |

四项均只修改现有语义维护入口，没有新类、转发层、状态、依赖或机械拆分。
Q01 只调整校验顺序；Q02 不裁剪合法 ORIGIN 后缀；Q03 的环境变量只控制编译；Q04 不依赖摘要中的旧文件位置。
每项先执行新增负例，再实施、验证和检查 Diff；新增测试与 HEAD 实现还在临时副本重新组合，
四组均以退出1和相应缺陷诊断失败，没有回退工作树或把失败当作成功。

证据根为此工作树的 `build/verification/`。record.py 保存完整 argv、退出码、耗时、执行前后跟踪文件摘要和日志。

| 实际命令或范围 | 结果 | 证据 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`，复用现有离线 Conan home/profile，DCP_OFFLINE=1、DCP_USE_OFFLINE_ENV=0 | 三个正式程序构建通过，78.511秒 | debug-production-build.json/log，含完整环境参数 |
| `DCP_BUILD_JOBS=4 python3 scripts/run_tests.py debug --suite scripts -- --parallel 2` | 当前脚本消费者17/17，CTest 165.61秒，含消费者编译166.049秒；无源码漂移 | scripts-final.json/log、scripts-final-ctest.log |
| 新增回归与基线四份实现组合，在临时副本执行 | 四组预期失败均复现；基线内层退出码均为1 | baseline-replays.json、01-state-baseline、02-rpath-baseline、03-jobs-baseline、04-cache-baseline.log |
| 七份改动 Python 文件 AST、`bash -n scripts/build.sh`、`git diff --check` | 全部通过 | changed-python-ast、changed-shell-syntax、diff-check.json/log |

完整脚本回归使用独立 user/network namespace、映射原 UID，回环配置后撤销额外 capabilities；
仅在临时安装根运行进程，没有停止已有服务。组件包测试使用真实正式程序和三种声学拓扑；
缓存入口故障注入使用真实 sha256sum、Conan/CMake stub，未执行真实外部缓存恢复。
全量17项完成后只补充本节文档，不再修改已验证代码。

残余验证边界：Q01 未扩大到文件并发替换；Q02 为 Linux x86_64 ELF，未验收 ARM；
Q03 未做内存压力测量，并行数不代表内存硬上限；Q04 不覆盖校验与恢复之间的归档并发替换，
缺失 sidecar 时仍沿用原来的可选校验政策。
本次没有修改 C++，未运行 clang-tidy、Sanitizer、Release 或全部112项；提交依用户后续授权执行，未合并、推送或部署。

### 留待人工审批的候选

| 级别与证据状态 | 问题、影响 | 建议方案与验收 |
|---|---|---|
| P2，已复现校验结果 | Endpoint.cpp 的 DNS 标签校验没有拒绝首尾连字符；探针显示 -node.example:8720、node-.example:8720 均返回 true，PluginRegistrationRpc 消费此规则 | 在标签结束处核对首尾字符，并保留 IPv4、IPv6、DNS 长度和允许主机政策；涉及公共登记接纳语义，审批后补 endpoint 与登记/心跳消费者回归 |
| P2，静态风险，未观测到碰撞 | Uuid.cpp 仅用一次 random_device 输出播种 mt19937；本机结果类型32位，跨线程/进程的初始随机状态空间受限，影响实例、请求、任务和文件标识 | 审批后采用多字随机播种且保持规范小写 v4 文本，验证可控随机源、线程/进程隔离及所有身份消费者；不以少量去重测试宣称无碰撞 |

两项探针结果及编译源码位于 pending-probe.json/log、pending-probe.cpp；生产实现未改。
其余审查范围内没有发现证据和验证收益足以支持本轮安全实施的候选，结束本轮四项改进。

## 2026-10-19：明确建议控制流整改（当前局部验收）

先将当前126文件更新提交为`08090ba4dcc8271d5ef3c50529aad79f990e6410`，提交后工作区干净，
再实施全量审查中的25项明确建议。25项低收益可选保持原文；本轮13个C++、6个Python文件及离线摘要改变，
公共接口、协议、容量、错误事实及生命周期保持。完整逐项说明见[整改台账](reviews/readability-2026-10-19.md)。

证据位于`build/verification/control-flow-implementation-2026-10-19/`，聚合入口为
`implementation-summary.json`，完整argv、源码摘要和输出见逐命令JSON/log。

| 本轮实际检查 | 结果 |
|---|---|
| 正式run_tests.py入口，Debug精确22消费者，并行3、自动重编依赖 | **22/22，55.02秒**；含编译67.93秒 |
| 相同选择Release | **22/22，54.50秒**；含编译72.14秒 |
| LLVM18 tidy，13个修改生产编译单元 | **13/13，退出0**；51条未修改行提示，无error/改动行诊断 |
| LLVM18格式13文件、Python AST 6文件 | 通过，不生成Python缓存 |
| `.offline-env/verify.sh` | 受控摘要及16个归档通过 |
| 25个optional原片段、文件边界与运行期间源码摘要 | 全部保持，限定25个明确建议 |

RPC/进程沿用独立网络命名空间和临时根，当前UID及撤销额外capabilities，记录器限制四核。
没有新增公共抽象或测试；无实际持有期变化，不重跑Sanitizer或全仓测试；真实systemd/Docker/ARM与外部Global未验收。
当前新整改保留未提交工作区，不推送。下文保留前一阶段审查与实施记录，不作为本轮通过证据。


## 2026-10-19：全量控制流复审（静态审查，候选未实施）

针对“是否只有8处”的追问，全量复审224个自有代码文件、41064行，另补核6份容器/CI声明文件内嵌命令。
确认25处明确建议（业务/框架/通信/基础设施16、部署构建工具9）及25处低收益可选整理；前次8处抽查已包含其中。
完整位置、确定改法、保行为边界、必要保留结构及未来验收入口见[整改台账](reviews/readability-2026-10-19.md)。

本次仅审查及续写文档，所有新增候选尚未实施，没有运行构建或测试。
证据位于 `build/verification/control-flow-audit-2026-10-19/`：`inventory.json`、四份分域JSON、
`embedded-declarations.json`、`summary.json`及最终静态核对记录。
覆盖、源码摘要、行号和注册消费者已核对；下节局部运行验收及更早全套结果均保留各自源码边界。


## 2026-10-19：HttpGateway 分支主线补充（最新局部验收）

按用户给出的守卫分支结构展开 ExecuteInvocation，正常等待完成先返回，等待失败后顺序处理取消记录、
结果状态及超时/断连竞争。保留原 HTTP 状态、JSON、取消/读取调用次序和异常边界；CR03 补充相应规则。
此前跨模块抽查确认8处同类候选；现由上节全量复审清单承接，前次抽查不代表全仓总数。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `python3 scripts/run_tests.py debug --regex '^dcp_platform_api_(service\|server)_test$' -- --parallel 2` | **2/2，11.57秒**；受影响消费者已重编，覆盖既有成功/失败/期限、断连与停止行为 | build/verification/readability-flow-2026-10-19/http-tests.json/log |
| `python3 scripts/verify.py tidy --mode debug src/platform/api/HttpGateway.cpp` | 退出0；仅保留未修改头中的提示，无改动行诊断 | 同目录http-tidy.json/log |
| `python3 scripts/verify.py format src/platform/api/HttpGateway.cpp`、`git diff --check` | 通过 | 同目录review.json及本次差异 |

本次测试沿用独立网络命名空间与临时目录，未修改额外生产文件或接口。
下节全套结果对应本次补充前快照；本次局部等价调整没有重跑Release/全套/Sanitizer，不将旧结果当作当前源码的全套通过。

## 2026-10-19：R01～R34 自有代码可读性整改（前一阶段验收）

实施基线 `0061db6e0ac30e9af9933b1ee6cc4c621a51a454`。完整实现、消费者、保行为边界与逐项完成状态见
[全域可读性整改台账](reviews/readability-2026-10-19.md)。当前架构与接口以 architecture/reference 和本节对应源码为准。
下文保留先前阶段原始记录与当时的“本轮/当前”措辞，不作为本次通过证据。

本次没有调整 HTTP v4、RPC v12、BTL1、Model ABI、容量或数值规则；配置诊断具体化并迁移测试消费者。
保留用户 PluginInvocationRpc 原有三元排版与空行；未提交、部署既有安装或迁移用户数据库。
证据根为 `build/verification/readability-2026-10-19/`，汇总入口 `final-validation.json`；
逐命令 JSON 包含 argv、退出码、耗时、环境与执行前后源 SHA-256，完整输出保存在同名 log。

| 实际命令/范围 | 最终结果 | 证据 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`；同样执行 release | 三个正式程序两配置构建通过，最后 LocalTask 调整后重建 Debug | debug-final-build、release-build、release-final 的 json/log |
| `python3 scripts/run_tests.py debug --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic --suite scripts -- --parallel 3` | **112/112，246.35 秒**；最后局部调整再精确补验 **4/4，7.16 秒** | debug-selection.txt、debug-final、debug-frozen-recheck 的 json/log |
| 同一八模块 Release 选择，`--parallel 3` | **112/112，186.31 秒**，含全部消费者增量构建 | release-selection.txt、release-final.json/log |
| Debug Conan 工具链与 address,undefined 编译参数，精确构建/CTest 17 个容量与生命周期消费者 | **17/17，14.62 秒**；最终持有期和异步回归内容已重建 | asan-selection.json、asan-config、asan-final-build、asan-final-tests 的 json/log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`；同样执行 release | 两配置真实依赖守卫通过 | debug-final-dependencies、release-final-dependencies 的 json/log |
| `.offline-env/verify.sh`、`.offline-env/verify-closure.sh` | 静态摘要、16 个节点的空缓存/禁 remote/两配置闭包通过 | offline-verify、offline-closure 的 json/log |
| 67 个本任务改动 C++ 文件 LLVM 18 格式；Python AST、Shell 语法、四个 CMake token 比对、`git diff --check` | 通过；只读比较时屏蔽原用户排版，源文件中的该块保持原样 | final-source-audit.json、tooling-static.json |
| `python3 scripts/verify.py tidy --mode debug <本轮src下改动cpp>`，逐单元执行，最多2并发 | **34/34** 退出0，NodeExecutionService最后修改单独复验通过；无新增抑制 | tidy/selection.txt、final-summary.json、diagnostics.json及逐单元记录 |
| `python3 scripts/verify.py output` 及两配置 verify 合同测试 | 普通生产裸输出拒绝、三个正式 Main 允许、注释/原始字符串/失效旧豁免通过 | output-rule.json/log、两配置scripts suite |
| 显式 Global HTTP 桥和 nlohmann/json 头执行 `run_external_acoustic_tests.py` | **9项协议检查 + combined/control_execution 两种真实 DCP 拓扑**通过，每拓扑13场景 | external-acoustic.json/log及external-acoustic/分项日志 |
| 当前文档、接口说明及本地链接复核 | 25份文档、69个链接、12项关键事实检查通过，11组发现已关闭 | documentation-audit.json；最终文件摘要见final-source-audit.json |

RPC/进程与外部消费者测试均使用独立 user/network namespace，回环就绪后撤销额外 capabilities，
保持实际用户 UID；所有安装/卸载只操作临时根，未停止已有服务。记录器用四核亲和性约束构建并行。
Sanitizer 开启 ASan/UBSan/LSan、错误即停与 strict_string_checks，仅沿用 BrpcLeak.supp，第三方 Conan 依赖未重新插桩。
tidy的153条提示去重90条均在当前差异未修改行，无error或修改行诊断；不将位置分类视为历史基线复跑。

首轮 Debug **109/112**，两处旧测试消费者和缺 patchelf 的打包失败均保留原日志，修正/恢复后完整复验通过；
patchelf 仅解压到 build/package-tools，没有安装系统包。Release守卫首次因消费者未构建失败，最终构建后复验通过。
实施中既有build目录曾消失，未查到触发来源；源码、Git与Conan缓存保留。本次所需产物和验收全部重建，
原历史产物/部分日志无法恢复，不引用为通过证据；恢复说明见 baseline-recovery.txt。

未验收真实 systemd/cgroup、真实 Docker 镜像或 ARM 实机；不从脚本stub外推。外部桥真实编译，
DCP正式进程真实运行，Global业务入口仍为已有桩，未声明完整Global生产集成通过。
外部算法、历史SQL、公共协议及运行依赖未修改；本轮不以问题数量、格式或测试通过承诺不存在其他可读性问题。

## 2026-10-19：第11节校验归属整改（当前验收）

本轮基线 `0959208849b7209a0f2dbc4a5718a0ac817cfbaf`，执行范围为计划第11节的25项。
下方同日其他条目记录先前各轮结果；当前展示名、Schema和校验维护位置以本节与现行architecture/reference为准。
证据目录：`build/verification/validation-convergence/`，包含完整命令、构建目标、选择、日志、耗时及源码哈希。
所有RPC/系统测试使用独立网络命名空间和临时数据/安装目录，未停止已有服务或迁移用户静态数据库。

| 实际命令与范围 | 结果 | 证据 |
|---|---|---|
| 按第11节阶段选择，以 `cmake --build build/debug --parallel 4 --target ...` 预构建，再通过 `python3 scripts/run_tests.py debug --regex ... -- --parallel 3` 运行 | V1 6/6；V2 18/18；V3 14/14；V4 30/30；V5 21/21；V6 15/15；V7 32/32（含17项脚本） | V1/V2-final/V3/V4-final/V5/V6-final/V7.json与对应build/tests.log |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`；同样执行release | 两套正式构建通过，分别85.18秒、101.29秒 | V8-final-production-builds.json及两套final-production-build.log |
| `python3 scripts/run_tests.py debug --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3`；同样执行release，均先按当前目录预构建消费者 | Debug **95/95，59.86秒**；Release **95/95，52.69秒** | V8-final-debug.json、V8-final-release.json与对应tests.log |
| `python3 scripts/run_tests.py release --suite scripts -- --parallel 3` | **17/17，134.37秒** | V8-final-release-scripts.json及tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`；同样执行release | 两套依赖守卫通过 | V8-final-debug/release-dependencies.log |
| `python3 scripts/verify.py format <76个明确修改文件>`；混合差异文件在只读副本屏蔽原用户排版后按LLVM18比较；`git diff --check` | 77个C++文件格式通过，原用户三元缩进和空行保留，源码与真实索引未变化 | V8-final-format.json/log/files.txt，混合文件diff为空 |
| `python3 scripts/verify.py tidy --mode debug <58个修改编译单元>` | **未通过：108条error**；74条定位在HEAD相同代码，34条本轮相关已处理；未自动修复 | V8-tidy.json/log、V8-tidy-errors-classified.json |
| 对33个修改生产编译单元逐一执行 `python3 scripts/verify.py tidy --mode debug <unit>`，共3并发，不使用行过滤 | **33/33通过**；FastAcoustic有两份编译命令，实际34次生产分析 | V8-tidy-final-production.json/log及逐单元命令 |
| 九个修正测试使用相同配置、编译数据库及GCC兼容参数，以 `clang-tidy-18 ... --line-filter=<当前git diff新增/改动行>` 复验 | **9/9通过，新增error为0**；这是改动行检查，不能视为完整测试tidy通过 | V8-tidy-final-changes.json/log及逐单元命令 |
| ASan/UBSan配置 `build/fast-acoustic-asan`，按第11节24项精确选择先构建18目标，再执行 `ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2 -R ...` | **24/24，19.47秒**，ASan/UBSan/LSan通过 | V8-asan-configure.json/log、V8-asan-env.json、V8-final-asan.json与build/tests.log |

阶段首轮失败已保留：V2 16/18、V4 29/30、V6 14/15分别是旧空展示名/旧writer校验断言、
新增容量错误码和HTTP字段层级用例错误。负例已迁至真实接纳入口，修正后完整阶段选择和最终两配置七模块均通过。
这些失败记录不算通过；未为维持旧测试恢复重复校验。
完整58单元tidy的失败也原样保留：其中74条可以映射到HEAD同一代码，并非已经执行过HEAD完整tidy的证明。
本轮相关项通过显式保护测试optional、Reflection注入未知线上枚举，以及为已由Validate建立的两处长度缓存写明精确分析豁免处理；
未恢复重复生产判空、未降低配置、未关闭WarningsAsErrors。33个生产单元全量与9个测试改动行复验均退出0。
完整测试tidy未获得清零证据；命名/复杂度提示按现有配置记录，不为指标机械拆分。

回归覆盖：最终覆盖配置与无资源诊断、非法广告不创建载荷目录、每操作结果限额相等、空正文、候选边界和超限统计、
无回调/无租约进度与取消优先级、完整流长度和准确回执、ACK与确认恢复、一次执行/完成与真实资源退出、
畸形既有引用的精确关联与错误分类、4096满额及拒绝后信用保持、Schema7/8/9固定历史路径到10的无损迁移、
迁移失败原库不变和10幂等、展示名空/控制字符/512字节与多字节边界、正式登记到HTTP/投影/终端的原值往返与转义。

输入/结果正上限仍由实例配置产生，零字节正文合法；128/512/64/4096数值保持，本轮未做容量调优或性能结论；未覆盖aarch64构建和Release静态分析。
Sanitizer开启泄漏检测和遇错停止，沿用唯一既有 `test/sanitizers/BrpcLeak.supp`，未新增抑制；第三方依赖未重新编译为Sanitizer。
静态库已升级Schema10，程序只读拒绝旧库，需显式迁移并配套更新组件；运维投影继续为独立v10。
未执行真实部署、推送或用户数据库迁移；本轮验收完成后按用户 `commit` 指令提交，原有无关排版保留在工作区。
最终代码/格式快照核对见 `final-source-audit.json`。


## 2026-10-19：执行链重复校验精简

检查范围为公共合同、目录接纳与冻结、任务树/协调器、插件装配、静态身份查询及 RPC/流收发。
本轮确认并精简三项：TaskTree 构造时不再遍历已由目录校验并冻结的全部发布；静态展示文本的长度只在
ReadText 读取边界检查，内容校验删除重复长度判断和未使用的 allowEmpty 参数；入口已校验且由 SQL 精确匹配的
plugin_id/version 不在结果读取时再次判空或解析。ReadRelease 的外部模型元数据与组合关系检查保留。
等待或重取锁后的租约、取消、期限、容量及实例代次复核保留；实例能力组合、协议字段转换与准确回执匹配
具有各自新增上下文，本轮未将其视为重复语法检查删除。未新增校验层、包装类型或公共接口。

| 实际命令/范围 | 结果 | 证据 |
|---|---|---|
| 按当前 CTest 目录选择下述 11 项消费者，以 `cmake --build build/debug --parallel 4 --target ...` 预构建 | 正式 Platform、Model、M1 及选定测试消费者构建通过 | build/verification/redundant-validation/build.log、test-selection.json |
| `./scripts/run_tests.py debug --regex '^(dcp_platform_(node_directory\|job_task_tree\|job_task_coordinator\|job_service\|api_service\|m1_.*)_test\|dcp_plugin_identity_resolver_test\|dcp_model_process_test)$' -- --parallel 3` | **11/11，5.82 秒**；含真实 Model、HTTP 根任务及同实例/跨插件/分离节点/混合节点四种 Workflow 拓扑 | build/verification/redundant-validation/tests.log |
| `python3 scripts/verify.py format <本轮5个手写C++文件>`、`git diff --check` | LLVM 18 格式及差异检查通过 | build/verification/redundant-validation/build.log |

新增回归验证非法版本报告不能替换有效冻结快照，静态展示名称为空、超出 512 字节或含控制字符时仍被拒绝，
并保持查询只读。其余冻结发布归属、实例匹配、取消与等待容量行为由现有任务树/协调器和系统测试覆盖。
测试沿用独立网络命名空间，未占用已有默认端口服务。本轮未运行全仓、Release、Sanitizer、性能或真实部署；
未推送、发布或修改用户静态数据库。

## 2026-10-19：删除公共文本格式校验模块

删除 `ValueFormat.h/.cpp`、两个公共接口及构建引用；普通插件/操作名称不再共用字符语法，登记保留非空和
128 字节上限，调用按目录原值匹配。requestId 由 DCP 生成并按原值关联，内部任务树不重复扫描文本格式；
HTTP/RPC 接收边界保留必要的必填与字节上限。Model 组合身份的规范构造和静态 Schema 9 保持，
冻结发布版本、索引一致性、实例绑定、目录冲突及取消记录容量规则保留。
证据目录为 `build/verification/remove-value-format/`，基于本次实际源码验证。

| 实际命令/范围 | 结果 | 证据 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`；按当前 CTest 目录以 `cmake --build build/debug --parallel 4 --target ...` 预构建六模块消费者 | 正式程序和受影响消费者构建通过 | build.log、test-selection.json |
| `./scripts/run_tests.py debug --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | 首轮 **84/86，56.22 秒**；两项失败均为旧字符格式拒绝断言，不作为整套通过 | tests.log |
| `./scripts/run_tests.py debug --regex '^dcp_platform_(api_route\|execution_wire_contract)_test$' -- --parallel 2` | 同步旧断言并保留空/超长拒绝回归后 **2/2，0.02 秒** | recheck.log |
| `./scripts/run_tests.py debug --regex '^dcp_platform_job_(task_tree\|task_coordinator)_test$' -- --parallel 2` | 冻结发布版本及索引一致性检查保留后的最终复验 **2/2，0.29 秒** | tree-recheck.log |
| `./scripts/run_tests.py debug --suite scripts --regex 'proto_generation\|target_dependencies\|plugin_db' -- --parallel 2` | **3/3，5.24 秒**，含静态身份库合同 | script-tests.log |
| `python3 scripts/verify.py format <20个本次手写C++文件>`、`git diff --check` | LLVM 18 格式及差异检查通过；两个旧公共接口及 include/构建引用无残留 | cpp-files.txt、format-final.log |

回归覆盖名称按原值匹配、带空格/非 ASCII/内嵌零的关联值完整往返与取消、RPC 空及超长字段拒绝、
1024 条取消记录上限及满容量重复取消、静态 Model 组合身份和目录只读查询。系统测试沿用独立网络命名空间，
不占用已有默认端口服务。本次未运行 Release、Sanitizer、性能或真实部署，未推送、发布或修改用户静态数据库。

后续删除 `MakeModelPluginId` 中类型首字符和字符集合的重复校验，仅做 ASCII 转小写、正十进制 ID
归一化与身份拼接，保留既有空字段和字节上限。类型命名约束由静态目录写入合同维护，是否登记由查询确认。
定向构建合同、身份解析、Model 包、正式 Model 进程及其消费者后，执行
`./scripts/run_tests.py debug --regex '^(dcp_contracts_plugin_contract_test|dcp_plugin_identity_resolver_test|dcp_model_package_test|dcp_model_process_test)$' -- --parallel 2`
结果 **4/4，3.53 秒**；新增带分隔符的未登记类型构造后由目录返回 NotFound 回归，数值 ID 归一化规则保持。
四个修改后的手写文件格式及差异检查通过，见 model-build.log、model-tests.log、model-format.log。

## 2026-10-19：统一注册操作调用规则

注册操作统一允许根调用和有效 Workflow 父任务的子调用；移除 Public/Internal、跨插件依赖授权及其配置。
保留 Compute/Workflow、实例启用子集、输入输出容量、冻结发布及任务树约束。
公共 RPC 仍采用 v12，原 visibility 字段编号与名称保留但不再读写；旧宿主要求该字段，须与 Platform 配套重新构建。
运维投影删除可见性列及 JSON 字段并升级为格式 10，默认 `data/platform_runtime_v10.db`；静态身份库仍为格式 9。
证据目录为 `build/verification/unified-operations/`，以下为本次实际验证。

| 实际命令/范围 | 结果 | 证据 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` | 正式 Platform、Model 和声学程序构建通过；首次构建被另行修改的 HostProcessExitGuard 构造语法阻断，经用户授权仅修复语法后通过 | debug-build.log、debug-build-final.log |
| 从当前 CTest 目录选取 contracts/transport/platform/plugin_framework/model/fast_acoustic 消费者，以 `cmake --build build/debug --parallel 4 --target ...` 预构建 | 选定消费者全部可构建，具体目标保存于选择记录 | test-selection.json、consumer-build.log |
| `./scripts/run_tests.py debug --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | **86/86，57.81 秒**；含 43 项 unit、19 项 integration、24 项 system | tests.log |
| `./scripts/run_tests.py debug --suite scripts --regex 'dcpctl_status\|proto_generation\|target_dependencies' -- --parallel 2` | **3/3，0.32 秒** | script-tests.log |
| `python3 scripts/verify.py format <本次手写C++文件>`、`git diff --check` | LLVM 18 格式及差异检查通过；保留用户已有 ValueFormat.cpp 改动 | cpp-files.txt、format-final.log |

后续目录查询精简：仅保留 `ListPluginPublications` 直接聚合在线实例的已启用操作，删除双入口、
`ListDescriptors` 及布尔模式；完整发布定义仍保留在实例广告和运维快照中。NodeService 保留锁与时钟采样职责。
`./scripts/run_tests.py debug --suite platform --regex 'node_directory|node_service|node_session|node_control_rpc|api_service|m1' -- --parallel 3`
在上述隔离网络环境中 **9/9，2.40 秒**；目标预构建及测试日志为 directory-build.log、directory-tests.log。
最后新增快照保留完整定义断言后，`./scripts/run_tests.py debug --regex '^dcp_platform_node_directory_test$'`
再次 **1/1**，见 directory-final-test.log；六个相关手写文件 LLVM 18 格式及 `git diff --check` 通过。

新增和调整的行为回归包括：注册 Compute 可作为根且不能派生子任务、跨插件调用无需声明依赖、
整树冻结发布失效不回退、发现聚合各实例启用操作、未注册/未启用操作拒绝、默认入口歧义与容量拒绝、
Proto 旧可见性字段退役、受管格式 7/8/9/10 投影重建，以及运维读取旧库时只读拒绝。
系统测试在独立网络命名空间运行，保留已有默认端口服务；使用 user namespace 映射当前用户，
配置回环后通过 setpriv 撤销额外 capabilities，未以 root 绕过失败路径。
本次未运行 Release、Sanitizer、真实部署或性能验证；未推送、发布或修改用户静态数据库。

## 2026-10-19：架构审查报告修订及剩余问题实施

基线 `5aedff09`，VERSION 1.6.1、HTTP v4/RPC v12、C++17；用户授权修订方案并执行。
范围与当前裁决见[修订报告](<DCP 架构与代码审查报告及整改方案.md>)文首，旧 408a6242 记录保留历史含义。
F08/F09/F10、F13 中转遗漏已修复，F02/F06 回归与 F03 文档已补齐；C01 保留 ResultWriter/Publish 回退。
resources/fastaf 仅修改根 FastAcoustic.cpp 的已有 TL 接入及说明，未修改其 src/include 内部原核或 Global。

本轮证据根为 `build/verification/report-remediation-2026-10-19/`，聚合入口 `final-validation.json`。
各 JSON 保存完整 argv、目标、退出码、环境及执行前后源码摘要；不是对上轮结果的引用。

| 实际命令/范围 | 结果 | 证据 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` 与 release；配置内按当前目录构建所选 78 个消费者 | 正式程序与消费者均构建通过 | debug-production-build.json、debug-final.json、release-final.json |
| `python3 scripts/run_tests.py debug --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 1`；同样运行 release | 两配置各完整所选 95/95，155.14/141.54 秒；源码无漂移 | 两个 selection.json、final.json、final-tests.log |
| 既有 `build/fast-acoustic-asan` 精确构建/CTest 十目标 | 整体 10/10，32.01 秒；启用 ASan/UBSan/LSan，源码无漂移 | asan-final.json、asan-final-build.log、asan-final-tests.log |
| 显式选择 17 份修改的 C++ 文件执行 LLVM18 格式检查，`git diff --check` | 通过；外部根接入单独选择，不扩展外部算法范围 | format-selection.json、format-final.json/.log |
| 项目 tidy 入口检查 NodeExecutionClient、NodeExecutionRpc、TaskStream、WorkflowRuntime；单独检查 FastAcoustic 根接入 | 无阻断；保留既有提示级诊断 | tidy.json/.log、acoustic-entry-tidy-final.json/.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 与 release | 两配置依赖、真实头、独立测试链接及动态库守卫通过 | dependency-guards.json、两个 dependency-guard.log |

95 项包含声学 HTTP 三拓扑、正式 Model/Workflow、根子任务、取消、结果确认和真实退出；不是全仓 112 项运行。
测试命令通过独立用户/网络命名空间执行，映射原 UID/GID 并撤销额外能力；现有业务服务未停止。
ASan/UBSan 环境与十个精确目标见 asan-final.json，仅沿用已有 BrpcLeak.supp；Conan 依赖未重新插桩。

旧实现失败回归独立留证：声学两项失败（缺省子进程 SIGSEGV）、Workflow 只读/消费异常占额失败，
两层真实 RPC 中转未采用更短期限/耗时已耗尽仍成功。对应 acoustic-red-final、workflow-red、relay-red/relay-red-final 的 JSON/log
保存真实命令和非零退出；没有回退源码或把失败当作通过。
首轮中转测试错误期待未经分类的错误码，已按现有 Unavailable 政策修正并补准确实例摘除/健康实例保留断言；
最终两配置完整重验通过。独立声学 tidy 首轮标准库探测失败，采用仓库读取的实际 GCC 位置后通过，原日志保留且检查未关闭。

新增惰性四场景为小内存正文；大文件沿用现有文件消费者回归及静态所有权核对，未新增惰性大文件专项。
未执行全套脚本/安装包、全仓 TSan、ARM 实机、跨机生产负载或全部科学输入；验收后用户追加授权提交，不推送、部署或发布。


## 2026-10-18：外部copy范围修正后的DCP整改

resources/fastaf本轮内核改动及专属测试已全部撤回，目录逐文件等于初始基线/HEAD。
当前为45项DCP保留整改、12项外部上游待办、1项SP14范围撤销。恢复后的Debug/Release各自完整112/112、17目标ASan/UBSan整体通过；源SHA无漂移。
新日志及完整argv/环境/摘要位于build/verification/design-remediation-2026-10-18/external-copy-boundary/，入口为final-validation.json。
此前48数值对照、19数学TU分析和全域<=5参数结论仅属于撤回前代码，不作为当前源码证明。
范围与逐项状态见[主计划第11.12节](DCP_1018_全域数据结构与API设计审查及整改计划.md)及
[外部copy边界修正](reviews/design-audit-2026-10-18/external-copy-boundary.md)。



| 当前边界的实际验证 | 结果 | 证据（external-copy-boundary目录） |
|---|---|---|
| 按CTest目录构建全部消费者；在原UID/独立网络中运行scripts/run_tests.py debug --suite all -- --parallel 2 | Debug完整112/112，源SHA无漂移 | debug-complete-result.json、debug-complete-{build,tests}.log |
| 同样构建Release并运行scripts/run_tests.py release --suite all -- --parallel 2 | Release完整112/112，源SHA无漂移 | release-complete-result.json、release-complete-{build,tests}.log |
| 重建17风险目标，ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2 -R 精确17目标 | ASan/UBSan整体17/17，源SHA无漂移 | asan-complete-result.json及其完整argv/env |
| scripts/verify.py format 本轮98份DCP C++文件；check-target-dependencies.py分别检查debug/release | 全部通过，外部copy未纳入格式扩域 | gates.json、format-selection.json、format.log、*-dependency-guard.log |
| 剥离既有身份解析/注释/格式差异的拟提交源码快照，以真实编译参数-fsyntax-only检查5个关键TU | ModelMain、FastAcousticMain、PluginIdentityResolver、NodeExecutionService、TaskCoordinator均通过；该检查不冒充完整运行测试 | commit-snapshot-syntax.json |

当前Git范围仅包含45项DCP实现和对应测试、文档；resources/fastaf无差异。既有身份解析函数化、ExecutionAdmission注释、
ExecutionCall格式和旧架构报告不纳入。4个混合文件按初始SHA恢复的基线剥离既有差异后精确暂存；工作区原内容保留。

## 2026-10-18：全域整改撤回前的历史验证（已被外部copy范围修正替代）

> 下表日志对应撤回外部内核修改前的源码；不代表当前58项全部实施或当前数学/AST验收。


本轮基线`7c0b94273963f69f6fabb8c9f5cfbfcda5452428`加已有工作区，Linux x86_64。
6项P1、30项P2、22项P3全部实施并完成正式消费者迁移。
[主计划第11.11节](DCP_1018_全域数据结构与API设计审查及整改计划.md)记录批次、设计与验证；
[最终逐项结果](reviews/design-audit-2026-10-18/remediation-results.md)和
[结构化状态](reviews/design-audit-2026-10-18/remediation-status.json)保存每项原问题、代码证据、验收条件及实际目标。
此前日期相同的其它阶段保持历史含义，不能混用通过结果。

证据根为`build/verification/design-remediation-2026-10-18/`，聚合入口`final-validation.json`；
每个`*-complete-result.json`保存实际argv、环境、完整目标、退出码及执行前后源码摘要。

| 实际范围/命令 | 结果 | 日志/机器记录 |
|---|---|---|
| 构建入口已配置环境后`cmake --build build/{debug,release} --parallel 4 --target <全部CTest消费者>`；`scripts/run_tests.py {debug,release} --suite all -- --parallel 2` | 两配置都执行112目标并通过111项；唯一失败是新增DirectDelivery测试错误门控前提，生产实现不变。修正该测试、分别重编译补测1/1后，各112个唯一目标均有最终通过证据。没有声称一次完整112/112 | debug/release-complete-{build,tests}.log、*-complete-result.json、*-direct-final-{build,tests}.log |
| 正式组件包系统目标：两配置全量中的`dcp_scripts_component_packages_test` | 完整包、安装/回滚、combined/control/execution角色、实际计算、升级/卸载通过；严格保留既有发布元数据冲突拒绝负例，以独立新版本验证新增正例 | debug/release-complete-tests.log |
| `cmake --build build/fast-acoustic-asan --parallel 2 --target <17个风险目标>`及`ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2 -R <精确17目标>` | 最终整体17/17，34.27秒，源码无漂移 | asan-complete-{build,tests}.log、asan-complete-result.json |
| 最终Debug正式数值程序与冻结P2原程序的48组输入 | BTL1头和正文逐字节一致，最大绝对误差0；稀疏/近源、非零W/F衰减、32材料组合与真实Eigen搜索另有独立缺陷回归 | final-numeric-comparison.json；两个*-final/comparison.json |
| 独立外部消费者真实入口重编译示例与两客户端 | 协议9/9、combined/control_execution各13场景，25.321秒，退出0；Global桥只读，DCP消费者编译无诊断 | sp15-external-final.json/.log |
| `scripts/verify.py format <142个本轮C++文件>`，随后单独复核最终DirectDelivery测试 | LLVM18格式通过 | final-all-format-selection.json、final-all-format.log、final-direct-format.json |
| 相关生产TU及19个数学TU的`scripts/verify.py tidy --mode debug <实际单元>` | 阻断已修复并复验；未关闭检查，保留既有提示，不声称全仓零告警 | final-validation.json列出各轮日志；数学详见`build/verification/fastaf-remediation/math-final-validation.json` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`及release | 两配置生产禁链、真实头依赖、独立测试链接/动态库门禁通过 | final-dependency-guards.json、final-*-dependency-guard.log |
| 当前全域AST+文件SHA；43个Python文件显式参数门禁；独立benchmark CLI | 183配置0解析错误、342文件/22,121符号无遗漏；2,610个自有API、658组有参lambda最多5参，Python无超限；两个CLI探针58/58 | `docs/reviews/design-audit-2026-10-18/final-coverage.json`，final-python-parameter-check.json、support-benchmark-probe.json |

ASan实际环境为`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`和
`LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp`。
HTTP线程断言传播追加6个真实错误请求反例，failure/success模式均明确使主unittest失败；记录于sp13-error-propagation.json。

17个目标包含JobService、TaskCoordinator、NodeExecutionClient、NodeDirectory、NodeTaskRpcBinding、RuntimeDb、
NodeExecutionService、ExecutionInstance/OutcomeFlow、PluginRuntime/Workflow/TaskDelivery、TaskStream/DirectDelivery及三声学目标；
精确目标名和正则见asan-complete-result.json。Conan依赖未重新插桩，未新增抑制。

为保留用户已运行的默认端口服务，全量系统与外部HTTP入口使用：
`unshare --user --map-current-user --net --keep-caps sh -c 'ip link set lo up && exec setpriv --bounding-set=-all --inh-caps=-all --ambient-caps=-all <实际命令>'`。
映射原UID/GID，撤销额外capabilities后运行，未以root绕过只读/失败路径测试。
旧失败日志均保留；最后仅测试门控改动的SHA及生产不漂移记录在final-validation.json。

边界：当前Linux x86_64实际配置以外的条件编译/aarch64、全仓TSan、真实Docker及生产部署、全部科学输入和性能测量未覆盖。
Docker脚本失败/竞争使用真实shell与临时命令替身；CLI探针不作性能结论。
本轮计划内无未完成项，未提交、推送或部署。

## 2026-10-18：唯一输入流头与固定结果上限（L0～L2）

基线 `9aee1038`，计划提交 `5fbcecdb`，完整实现 `1466fcfc`；Linux x86_64。
完整范围见[实施计划第10节](DCP_1017_公共合同与执行链精简实施计划.md)。
证据目录 `build/verification/fixed-contracts-2026-10-18/`，以下历史验证不作为本轮证据。

| 实际命令/范围 | 结果 | 日志 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`，按当前CTest目录选取七模块消费者并以`cmake --build ... --parallel 4 --target ...`预构建 | 正式程序、95项测试对应的78个消费者目标全部可构建；首轮旧API遗漏已修复 | dcp-fixed-debug.log、dcp-fixed-final-debug-build.log |
| `./scripts/run_tests.py debug --suite infra --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3`；随后精确重跑下述4个失败目标 | 首轮91/95；修正后的4/4，2.11秒。未把首轮失败描述为整套通过 | dcp-fixed-debug-tests.log、dcp-fixed-debug-recheck.log |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh release`，同样预构建95项/78个目标 | 正式程序和全部消费者可构建 | dcp-fixed-release-build.log、dcp-fixed-release-consumers.log |
| `./scripts/run_tests.py release --suite infra --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | **95/95，53.54秒**；涵盖combined、本地/远程Workflow、正式Model/FastAcoustic、取消、结果确认和真实退出；关键终态状态修复后整套复验 | dcp-fixed-final-release-tests.log |
| `./scripts/run_tests.py release --regex '^dcp_platform_execution_outcome_flow_test$' -- --parallel 1` | 最末测试注入变更后 **1/1，1.11秒**；生产实现未再次变化 | dcp-fixed-release-flow-final.log |
| `./scripts/run_tests.py debug --suite scripts --regex '^dcp_scripts_(proto_generation\|target_dependencies)_test$' -- --parallel 2` | **2/2**，公共Proto唯一生成与依赖规则通过 | dcp-fixed-scripts.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`，以及`build/release` | 两配置生产禁链、真实头依赖、独立测试链接及动态库检查通过 | dcp-fixed-debug-guard.log、dcp-fixed-release-guard.log |
| `python3 scripts/verify.py format <88个本轮手写C++文件>`，`git diff --check` | LLVM18通过；仅排除用户已有ExecutionCall.h构造格式，字段及无用include删除精确入提交 | dcp-fixed-format-acceptance.log、dcp-fixed-format-files.txt |
| `python3 scripts/verify.py tidy --mode debug`：PluginContract.cpp、NodeDirectory.cpp、TaskCoordinator.cpp、NodeExecutionService.cpp、WorkflowRuntime.cpp、TaskStream.cpp | 六个实现单元冻结源码复验通过，无阻断；保留既有复杂度、回调参数等提示，未扩大为全仓静态分析 | dcp-fixed-final-tidy.log；终态竞争修复后仅TaskStream再次分析：dcp-fixed-ack-tidy.log |
| `cmake --build build/fast-acoustic-asan --parallel 2 --target <下述八目标>`，随后带既有LSan抑制执行精确CTest正则 | 最终 **8/8，12.97秒**，ASan/UBSan；未关闭DCP检查，未覆盖未重新插桩Conan依赖 | dcp-fixed-asan-build.log、dcp-fixed-final-asan-build.log、dcp-fixed-asan-flow-build.log、dcp-fixed-asan-acceptance.log |

Debug定向复验正则为 `^(dcp_transport_task_stream_test|dcp_plugin_workflow_runtime_test|dcp_plugin_task_delivery_test|dcp_platform_job_service_test)$`。
失败修复包括：集合总接收容量不足采用资源不足错误，Job回滚场景改为实际输入能力失效，
测试重建generation刷新停止信号，建流前拒绝保留原错误码与诊断并保留拒绝流身份。
首轮编译和tidy诊断日志保留；旧预算参数及新增optional访问阻断均已修复，最终检查基于冻结源码。

新增行为回归覆盖：零字节及缺失/非法/越界流头、正文和缓存长度由拥有Payload建立、文件接收预留/创建失败释放、
所选实例固定能力与目录原子预留、首次绑定接纳不同输入容量配置且绑定后不可变、小父最终结果消费大子中间结果、
固定操作结果超限和集合总真实字节耗尽。TaskAssignment/ChildTaskHeader不再声明长度与结果预算；
SelectedOperation仅交付所选实例固定结果配置，平台根结果存储预留不向算法传播。


Sanitizer精确目标：`dcp_plugin_task_delivery_test`、`dcp_transport_direct_delivery_stream_test`、
`dcp_platform_job_task_coordinator_test`、`dcp_platform_job_task_delivery_test`、`dcp_plugin_workflow_runtime_test`、
`dcp_transport_task_stream_test`、`dcp_platform_execution_instance_test`、`dcp_platform_execution_outcome_flow_test`。
CTest使用上述名字组成的`^(...|...)$`正则，环境为
`LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp`。

Sanitizer首轮7/8：已发送完整终态后等待ACK跨期限，idle超时再次发布失败元数据。
修复为完整终态非阻塞写出与“等待确认”阶段在同一锁内迁移；期限只收敛现有50ms确认尾部，
不改写原报告、不刷新执行窗口。部分正文和写失败仍沿原失败路径；回归保留元数据只通知一次的断言，
将ACK放到期限后25ms以明确跨过20ms空闲检查。修复后的单元和整套Release重新验证。
后续拒绝场景暴露测试把断网当作明确Unavailable：改用现有RuntimeAdmission关闭接纳，Server保持在线，
验证503、NotStarted、零次执行且目录保留，不改生产错误映射。

P2待观察：端口复用测试曾出现一次`PluginHostApp::Stop()`超时；独立两目标复验及最终八目标集合均通过，
尚无组件级快照证明根因，不能宣称该间歇停止问题已修复。再现时应采集各阶段排空/确认快照；本轮未延长停止期限。
日志保留于dcp-fixed-final-asan-tests.log、dcp-fixed-asan-two-diagnostic.log及最终验收日志。
工作期间另有身份解析等并发改动，本轮不修改、不纳入提交；docs/architecture.md同文件只精确暂存本任务的期限说明。

本轮未执行全仓安装/部署/打包系统测试及性能基准运行。两份受API影响的性能探针仅做消费者迁移与语法核对，
不作为性能或链接验证证据。用户已有构造格式和未跟踪架构审查文档保留；未推送、部署或修改用户静态数据库。


## 2026-10-17：发布/正文双摘要删除与 RPC v12（D0～D3）

基线 `64d877ae`，Linux x86_64。实施提交为 `bed34397`（D0）、`20ad6db0`（D1）、
`0f4de7a0`（D2）；完整记录见 [实施计划第 8 节](DCP_1017_公共合同与执行链精简实施计划.md)。
本轮证据目录：`build/verification/digests-v12-2026-10-17/`，以下旧阶段记录保持历史含义。

| 实际命令/范围 | 结果 | 日志 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`，七集合消费者按 CTest 目录选择后以 `cmake --build build/debug --parallel 4 --target ...` 构建 | 最终全部消费者可构建；首轮修复旧接收器参数/聚合字段/SQL绑定等迁移遗漏 | dcp-d3-debug-build.log、dcp-d1-consumers.log、dcp-d2-consumers.log |
| `./scripts/run_tests.py debug --suite infra --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | D1 94/95，端口占用导致 flow 测试启动失败后崩溃，单独复核通过；D2 93/95，旧摘要测试维度删除后的候选/版本预期修复，合同/目录/codec 定向 4/4 | dcp-d1-tests.log、dcp-d1-flow.log、dcp-d2-tests.log、dcp-d2-fixed.log |
| 数据库、安装、CLI、协议脚本（精确命令见下文） | 6/6，19.31 秒；其中数据库 25 个用例、安装 87 个用例，含失败回滚、旧库迁移、只读解析和登记幂等 | dcp-d2-fixed-scripts.log |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh release`；同样按目录以 4 并发构建七集合消费者 | 正式程序及全部选定测试目标构建通过 | dcp-d3-release-build.log、dcp-d3-release-consumers.log |
| `./scripts/run_tests.py release --suite infra --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | **95/95，57.44 秒**；覆盖本地/远程 Workflow、正式 Model/FastAcoustic、HTTP v4、取消及确认恢复 | dcp-d3-release-tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 及 `build/release` | 两配置均通过生产禁链、实际头闭包、独立测试链接及动态库检查 | dcp-d3-debug-guard.log、dcp-d3-release-guard.log |
| ASan/UBSan 重建并执行 Payload、TaskStream、WorkflowRuntime、PluginTaskSubscription 四目标 | **4/4，4.76 秒**；沿用既有 brpc 泄漏抑制，不关闭 DCP 检查，未覆盖未重新插桩的 Conan 依赖 | dcp-d3-asan-build.log、dcp-d3-asan-tests.log |
| `python3 scripts/verify.py tidy --mode debug`，下述 9 单元 | 无阻断错误，保留复杂度、已有冗余初始化等提示；未扩大为全仓整理 | dcp-d3-tidy.log |
| `clang-format-18 --dry-run --Werror` 本轮 112 个修改后仍存在的手写 C++ 文件；`git diff --check`；`nm -C` 三个正式 Release 程序 | 格式及差异检查通过；只有当前 v12 实现，未链接 v10/v11；六个公共 Proto 保持 | dcp-d3-structure.log |

Tidy 精确范围：`Payload.cpp`、`FileStore.cpp`、`TaskStream.cpp`、`ExecutionCodec.cpp`、
`PluginContract.cpp`、`PluginIdentityResolver.cpp`、`RuntimeDb.cpp`、`ModelPackage.cpp`、`FastAcousticMain.cpp`。

脚本精确选择命令：

```bash
./scripts/run_tests.py debug --suite scripts \
  --regex '(plugin_db|package_install|dcpctl|proto_generation|target_dependencies)' \
  -- --parallel 2
```

Sanitizer 实际命令：

```bash
cmake --build build/fast-acoustic-asan --parallel 2 --target \
  dcp_infra_payload_test dcp_plugin_workflow_runtime_test \
  dcp_plugin_task_subscription_test dcp_transport_task_stream_test
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp \
ctest --test-dir build/fast-acoustic-asan --output-on-failure \
  -R '^(dcp_infra_payload_test|dcp_plugin_workflow_runtime_test|dcp_plugin_task_subscription_test|dcp_transport_task_stream_test)$'
```

未覆盖/环境限制：`dcp_scripts_component_packages_test` 实际完成全量包生成、索引与文件资产检查，
在显式绑定默认 `127.0.0.1:8720` 的负例准备阶段被端口占用阻断。只读检查显示已有 root 所有的
`/opt/dcp/bin/dcp_platform` 与声学进程；未停止或修改这些运行实例。后续默认端口安装、重装与卸载场景未通过，
不能用安装单元测试代替其系统覆盖；失败现场保留于 `build/debug/bundle-consumer-5bgd4sgd/`。
P2 测试风险：flow fixture 在启动断言失败后仍进入依赖未就绪对象的测试体，可能继发段错误，
本轮未扩展为端口分配/测试 fixture 重构。当前生产 Release 95 项不包含完整组件包安装系统测试。

发布身份和任务正文不再计算、传播或比较摘要；传输依靠长度、接收状态和结束帧完成接收判定。
归档/安装索引完整性与输入快照命名的 SHA-256 保留。未迁移用户实际静态库，未部署、发布或推送。


## 2026-10-17：调用上下文归位与 RPC v11（N0～N4）

本轮基线 `34fd2e1f`，Linux x86_64；阶段记录见
[实施计划第 7 节](DCP_1017_公共合同与执行链精简实施计划.md)。
证据目录为 `build/verification/contracts-v11-2026-10-17/`。下文 S0～S5 的结果属于前一轮，不能替代本轮验证。

| 实际命令或范围 | 本轮结果 | 日志 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` | 正式 Debug 构建通过；六套件首轮 86 项，修复后 22/22 失败项复验通过 | dcp-n2-debug-build.log、dcp-n2-tests.log、dcp-n2-rerun.log |
| N3 目录、投递、流、Workflow、任务树及正式系统链，精确 regex | 25/25；补充长度边界两目标 2/2；没有重复登记套件 | dcp-n3-regression.log、dcp-n3-length-regression.log |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh release`；最终消费者按 4 并发重链接 | Platform、Model、FastAcoustic 正式程序通过；最终修复已重链接 | dcp-n4-release-build.log、dcp-n4-final-consumers.log |
| `./scripts/run_tests.py release --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | 代码冻结后 86/86，54.95 秒；覆盖 HTTP、独立插件进程、本地及远程控制执行装配 | dcp-n4-release-final-tests.log |
| Proto 生成与依赖规则脚本；实际 Release 依赖守卫 | 脚本 2/2；生产禁链、实际头闭包、独立测试链接和动态库检查通过 | dcp-n2-script-tests.log、dcp-n4-final-dependencies.log |
| 复用 ASan/UBSan 树，重建 Workflow、PluginTaskSubscription、TaskStream 三目标后 CTest | 3/3，3.45 秒；沿用既有 BrpcLeak.supp，未关闭 DCP 泄漏检查 | dcp-n4-asan-final-build.log、dcp-n4-asan-tests-with-existing-suppression.log |
| LLVM18，14 个关键生产实现单元分阶段 tidy；改动手写 C++ 格式及 `git diff --check` | 最终无阻断，保留既有提示；不是全仓静态分析 | dcp-n2-tidy.log、dcp-n3-tidy.log、dcp-n4-tidy.log、dcp-n4-final-tidy.log、final-format.log |

Release 首轮 84/86：新增回归发现 NodeExecutionClient 仍把通信超时裁剪成任务期限，删除该裁剪后，
200 毫秒 RPC 等待与 2 秒任务期限的门控计算验证通过。错误 codec 直接读取错误，删除临时 DeliveryOutcome。
另一项满载生命周期用例曾在真实退出后等待结果元数据确认超时；单独复验、连续 20 次定向检查及最终完整
Release 均通过，没有以重试计算、跳过确认或放宽停止条件处理。该次竞争未稳定复现，原始失败日志保留；
若再次出现，应继续定位确认竞争，不能据此认定已找到根因。证据为 dcp-n4-release-tests.log、
dcp-n4-fixed-tests.log、dcp-n4-lifecycle-repeat.log。

Sanitizer 首次两项仅报告 brpc 1.18 `Server::StartInternal` 保留的 keytable pool；按仓库现有精确抑制复验，
没有新增抑制，没有把未重新插桩的 Conan 依赖计入覆盖。未覆盖 aarch64 实机、跨机器实网、全仓 tidy 或 TSan；
未部署、发布或推送。

## 2026-10-17：公共合同与执行链精简

计划、阶段提交、首次失败及修复记录见 [实施计划](DCP_1017_公共合同与执行链精简实施计划.md)。
基线 `05f809c5`，Linux x86_64；证据目录 `build/verification/contracts-2026-10-17/`。
结果仅覆盖本表与分阶段记录，不引用旧整改结果作为本轮通过证据。

| 命令/范围 | 实际结果 | 日志 |
|---|---|---|
| `./scripts/build.sh release` 配置，随后 `cmake --build build/release --parallel 4` | 三个正式程序构建通过；拆头导致的直接依赖遗漏已修正 | release-build.log |
| `python3 scripts/run_tests.py release --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | 86/86，67.60 秒；含跨进程/多节点/HTTP 与 Model/声学消费者 | release-tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、唯一归属、实际头闭包、独立值测试链接、动态库检查通过 | dependencies.log |
| `python3 scripts/verify.py tidy --mode release`，计划列出的 11 个关键生产单元 | 无阻断；保留长度/复杂度、多参数及命名等提示，按值完成回调仍负责捕获寿命 | tidy.log |
| 最终只删除 Codec 的 taskId 临时复制后，定向 Release Codec、对应 tidy、正式程序重链接 | 1/1、静态分析和重链接均通过；其他已通过结果不受影响 | release-codec-final.log、tidy-codec-final.log、release-relink.log |
| ComputeRuntime 最终报告竞争用例 `--gtest_filter=ComputeRuntimeTest.TimedOutExecutionRetainsFinalReportUntilDrainCompletes --gtest_repeat=50` | 修复后连续 50 次通过 | compute-final-report-repeat.log |
| ASan/UBSan 复用现有树，下面五项 | 5/5，4.79 秒 | asan-build.log、asan-tests.log |
| 全部本轮 C++ 文件的 LLVM 18 格式、`git diff --check` | 通过；最终 10 个 C++ 合同文件，六个公共 Proto 与基线相同 | 本轮补丁 |

首次 S4 完整运行为 15/16，ComputeRuntime 在最终报告等待中超时，阶段提交曾误记全通过，已更正。
单独重跑曾通过，但审查仍定位到监视/通知引用可能持锁析构、join 可能绕过停止期限的真实竞争。
修复将最后引用释放移至锁外、先有界排空后 join；增加报告回调重入与停止期限验证后，
相同 16 目标最终全部通过，再做上述 50 次竞争及 Sanitizer 验证。

```bash
cmake --build build/fast-acoustic-asan --parallel 2 --target \
  dcp_plugin_compute_runtime_test dcp_plugin_host_lifecycle_test \
  dcp_plugin_registration_client_test dcp_plugin_registration_session_test \
  dcp_platform_application_combined_lifecycle_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 1 \
  -R '^dcp_(plugin_(compute_runtime|host_lifecycle|registration_client|registration_session)|platform_application_combined_lifecycle)_test$'
```

Sanitizer 编译参数为 `-fsanitize=address,undefined -fno-omit-frame-pointer`，链接保持 address,undefined；
没有新增抑制，Conan 共享依赖未重新插桩。未做全仓无关模块、TSan、aarch64、多机实网、部署/发布或性能基准。
不由结构精简推断吞吐、时延或 RSS 改善。


## 2026-10-16：插件框架冗余代码整改

PF01～PF07 删除无消费者的预留入口、退出租约查询索引及根身份副本；Workflow 子调用统一经 invokeTask，
Runtime 统一经 PrepareTask/Task::Execute 交付 TaskOutcome，会话与输入预留由同一个租约接管。
Public/Internal、Compute/Workflow、实例启用能力、HTTP v4、RPC v10 及 Model ABI 的语义保持。
完整问题、实施范围和验收见 [整改方案](reviews/plugin-framework-unused-code-2026-10-16.md)。

证据目录：`build/verification/plugin-framework-cleanup/`，Linux x86_64。
整体验收通过子进程 CPU affinity 限制为四个 CPU，测试入口仍使用当前 scripts/run_tests.py 选择及构建消费者。
`validation-results.json` 保存各阶段实际展开的命令、退出码、耗时及日志路径。

| 实际命令与范围 | 结果及日志 |
| --- | --- |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` | 三个正式程序构建通过；`debug-build.log` |
| `./scripts/run_tests.py debug --suite plugin_framework -- --parallel 3` | 12/12，2.31 秒；`s3-framework-final.log` |
| `./scripts/run_tests.py debug --suite contracts --suite model --suite fast_acoustic -- --parallel 3`；随后精确复验 `^dcp_model_cli_test$` | 首次 12/13，修正 Model CLI 测试日志路径后失败项 1/1，1.06 秒；其余已通过项未重复运行。日志 `debug-consumers.log`、`debug-model-cli-final.log` |
| `./scripts/run_tests.py debug --regex "$systemPattern" -- --parallel 3`，下方定义完整选择范围 | 21/21，6.61 秒；`debug-system.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、源码归属、实际头依赖、独立测试链接和动态库检查通过；`dependencies.log` |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh release` | 三个正式程序构建通过；`release-build.log` |
| `./scripts/run_tests.py release --suite contracts --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | 25/25，24.32 秒；`release-consumers.log` |
| `./scripts/run_tests.py release --regex "$systemPattern" -- --parallel 3` | 21/21，5.01 秒；`release-system.log` |
| `python3 scripts/verify.py format`，显式选择本轮 18 个手写 C++ 文件 | LLVM 18 通过；`format.log` |
| `python3 scripts/verify.py tidy --mode debug`，显式选择 9 个改动编译单元；修正测试 optional 访问后精确复验 `test/plugins/framework/unit/PluginRuntimeTest.cpp` | 9 个单元完成分析，最终无阻断错误；`tidy.log`、`tidy-runtime-final.log`。保留范围外命名、复杂度及无效 move 等提示，无新增抑制 |
| `cmake --build build/fast-acoustic-asan --target dcp_plugin_runtime_test dcp_plugin_compute_runtime_test dcp_plugin_workflow_runtime_test dcp_plugin_task_subscription_test dcp_plugin_host_lifecycle_test --parallel 2`，再定向 CTest 运行这五项 | ASan/UBSan 5/5，3.59 秒；`asan-build.log`、`asan-tests.log` |
| 最后仅补测试 optional 的显式缺失分支后，精确重建并复验 `^dcp_plugin_runtime_test$` | Debug/Release/ASan 各 1/1，0.50/0.48/0.58 秒；`debug-runtime-final.log`、`release-runtime-final.log`、`asan-runtime-final.log`，该文件最终格式也通过 |
| 旧符号、退出租约根副本、双完成类型、Python 语法、方案相对链接及 `git diff --check` | 通过，最终 43 个相对链接有效；`audit-final.log` |

```bash
systemPattern='^dcp_(transport_(task_stream|subscription_stream|execution_codec)_test|platform_(job_task_coordinator|node_directory)_test|platform_(m1|data|cancellation|nested)_(same_instance|cross_plugin|remote|combined_remote)_test)$'
```

回归保留结果接收前额度拒绝、恢复 activity 后读取文件、乱序与窗口、惰性期限、零字节捕获尾部、
退出报告确认及首次停止期限；补充错误实例在预留前拒绝、单次会话/输入计费、完成回调异常后的排空。
阻塞退出报告测试使用异步提交，避免测试线程等待只有自身才能放行的报告。
Model CLI 两项失败来自既有测试假设 `logs/model.log`，基线默认值已经是 `plugins/model/logs/model.log`；
测试现显式指定临时日志文件，继续校验启动前拒绝的原因，不修改 Model 日志默认值或启动行为。

Sanitizer 复用已有 `build/fast-acoustic-asan`，保持 `-fsanitize=address,undefined -fno-omit-frame-pointer`，
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`；LSan 只使用
`test/sanitizers/BrpcLeak.supp`，保留 `print_suppressions=1`，无新增抑制。Conan 共享依赖未重新插桩。

首次 Workflow 迁移中的超额结果错误码断言、Runtime 测试调度及空绑定测试入口失败均已修正，失败日志保留，
阶段结论使用最终复验日志。clang-tidy 的两处 optional 解引用阻断项已经补齐显式检查；最后仅修改该测试，
只重新验证 Runtime、对应静态分析及格式，其余通过结论不受影响。
未执行全仓全量、TSan、aarch64、多机实网、安装包或正式 Global 业务链验收。本次按追加授权提交整改，未部署或发布。

## 2026-10-16：FastAcoustic 三文件收敛

现有原核 FastAcousticStatus/出参合同作为基线，封装收敛为 Main、最小装配头和完整实现。
统一 dcp::fast_acoustic_plugin::Descriptor/CreatePlugin/Configuration，删除重复结果值和私有头依赖。
原核、公共 framework、Platform、Global 实现未修改；未部署或发布。
方案及完成状态见 [实施记录](prepared-field-implementation.md#2026-10-16fastacoustic-三文件收敛)。
证据目录：`build/verification/fast-acoustic-three-files/`，Linux x86_64。

| 实际命令与范围 | 结果及证据 |
| --- | --- |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` | 正式程序构建通过；debug-build.log |
| `./scripts/run_tests.py debug --suite fast_acoustic -- --parallel 3` | 7/7、19.40 秒；原核/池、正式执行器、普通消费者及三种 HTTP 拓扑；debug-tests.log |
| 正式测试入口精确选择 json_input/input_snapshot_writer、依赖守卫/身份库脚本及八个独立值消费者 | 12/12、4.73 秒；consumers.log。守卫包含 33 个正反例 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、源码唯一归属、实际头闭包及链接检查通过；dependencies.log |
| `cmake --build build/release --target dcp_fast_acoustic_plugin dcp_fast_acoustic_executor_test -j4`；`./scripts/run_tests.py release --regex '^dcp_fast_acoustic_executor_test$' -- --parallel 1` | 构建通过，执行器 1/1、0.09 秒；release-build/tests.log |
| 按 Sanitizer 指南配置 build/fast-acoustic-asan，使用当前 Debug Conan 工具链和 address,undefined 编译/链接参数，重建执行器目标并定向 CTest | 1/1、5.85 秒；asan-config/build/tests.log，保留 detect_leaks、错误即停和既有 BrpcLeak.supp；Conan 共享依赖未重新插桩 |
| `scripts/verify.py format` 与 `tidy --mode debug`，显式选择两个生产实现、装配头及执行器测试（tidy 仅编译单元） | LLVM18 通过；format.log、tidy.log。提示级显式初始化及 GTest 宏复杂度诊断保留，未扩大框架整改 |

新增/迁移覆盖包括：合法输入配未知操作、固定工作额度与 SAX 预留、原核取消返回后复用池、独立 BTL1
头/单线程位模式及三种 TL 模式的并行 1e-3 dB 比较；正式 Main 的线程 1/2 配额、0/9 及空目录/策略
覆盖拒绝、忽略字段保持、默认目录按同名不同 endpoint 隔离、原文快照及写盘失败。
最终源码与空白/语法审查见 final-audit.log。提交衔接旧结果测试注册的退役，避免引用已删除实现。
未执行全仓全量、TSan、ARM、多机实网、安装包或正式 Global/Scjs 业务链验收。

## 2026-10-16：fastaf 状态码、出参与直接停止

FastAcousticLocal 改为返回 FastAcousticStatus，完整声场与错误信息分别通过 result/message 出参交付。
FastAcousticLocalResult 仅保存声场；失败保持 result 原值。删除取消/期限自定义异常类，物理校验、额度、
取消和超时不再主动抛出异常。CheckFastAcousticControl 使用 std::string&；追迹、任务提交、工作循环和
Gaussian 根据返回状态直接退出，所有已接收 future 与本次 TaskGroup 仍收敛后才报告失败。
库与原核自身的标准异常仍在入口转换，HTTP v4、RPC v10、BTL1 和常驻池所有权不变。

证据目录：`build/verification/fastaf-error-results/`，Linux x86_64。之前接口迭代的日志保留，以下以最终
状态码/出参及字符串引用版本为验收；最后的纯写法调整后另重建核心消费者。

| 实际命令与范围 | 结果及日志 |
| --- | --- |
| `./scripts/run_tests.py debug --suite fast_acoustic -- --parallel 3` | 7/7，19.48 秒；debug-final.log，含三种真实 HTTP 拓扑 |
| `./scripts/run_tests.py debug --regex ^dcp_fast_acoustic_core_test$ -- --parallel 1` | 状态赋值/判断分开后核心 1/1，4.42 秒；debug-style-final.log |
| `./scripts/run_tests.py release --suite fast_acoustic -- --parallel 3` | 7/7，19.47 秒；release-final.log，含核心、线程池、执行器、协议及三种真实 HTTP 拓扑 |
| `cmake --build build/verification/fastaf-consolidation/asan --target dcp_fast_acoustic_core_test dcp_fast_acoustic_thread_pool_test dcp_fast_acoustic_executor_test --parallel 2`；相同树 CTest 精确选择这三个目标 | ASan/UBSan 3/3，15.18 秒；asan-final-build/tests.log。开启泄漏与错误即停，沿用既有 BrpcLeak.supp；Conan 共享依赖未重新插桩 |
| `unshare --user --map-root-user --net bash -c "ip link set lo up && python3 test/FastAcoustic/system/run_external_acoustic_tests.py --global-root /home/ss/workspace/Global/models/fastAfModel --json-include /home/ss/.conan2/p/nlohmd014ef7748f4b/p/include --build-dir build/release --output build/verification/fastaf-error-results/external"` | 协议 9 项、combined/control_execution 各 13 场景通过；external-tests.log 与 external/。仅调用入口打桩，DCP 与算法为真实进程；固定端口位于独立网络 |
| 原核参考工具生成 after.btl，再与 fastaf-consolidation/baseline.btl 比较；`sha256sum -c` 既有 Global 五文件清单 | 152 字节串行 BTL1 完全一致，Global 五个文件摘要未变；summary.json、global-check.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、直接源码、实际头、独立消费者与动态库门禁通过；dependencies.log |

新增回归覆盖非有限/非法物理值、状态与错误文本、失败声场出参保持、库/线程池失败、工作中仅一次报告取消、
部分任务提交时取消、取消后复用，以及控制检查直接返回取消/超时。保留 A/B 任务组隔离、捕获析构及故障排空回归。
最后检查中发现 Windows 写入引入 CRLF，已仅在本轮编辑文件恢复 LF；最终格式与差异检查另记 format-and-diff.log。
本轮未全仓全量、TSan、ARM 或正式 Global/Scjs 业务验收；没有提交、部署或发布。

## 2026-10-16：fastaf 直接源码与 calculate 收敛

证据目录：`build/verification/fastaf-consolidation/`。Linux x86_64，保留已有算法数值修复；
正式 Global 源码未修改，未部署或发布。内部操作改为 calculate，HTTP v4、RPC v10 与 BTL1 不变。

| 实际命令与范围 | 结果及日志 |
| --- | --- |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug`、同入口 `release` | 两种正式构建通过；debug-build.log、release-build.log |
| `./scripts/run_tests.py debug --suite fast_acoustic --suite scripts -- --parallel 3` | 首次 23/24 通过；组件包用例遇到现有 8720 端口占用，未计通过；debug-tests.log |
| `unshare -Ucn --keep-caps -- bash -lc "ip link set lo up && ./scripts/run_tests.py debug --regex ^dcp_scripts_component_packages_test$ -- --parallel 1"` | 组件包最终 1/1 通过，137.23 秒；debug-package-final.log。与首次未受修改影响的 23 项合并，原选择 24 项全部通过 |
| `./scripts/run_tests.py release --suite fast_acoustic -- --parallel 3` | 7/7 通过，含三种真实 HTTP 拓扑；release-tests.log |
| `./scripts/run_tests.py debug --regex '^(dcp_contracts_plugin_contract_test\|dcp_platform_node_directory_test\|dcp_platform_api_route_test\|dcp_platform_api_service_test)$' -- --parallel 3` | 4/4 通过；consumers-tests.log |
| `./scripts/run_tests.py debug --regex` 精确选择公共 json_input、input_snapshot_writer，`-- --parallel 2` | 2/2 通过，覆盖正文语法、嵌套、DOM 与快照边界；input-consumers.log |
| 正式入口选择执行合同、执行准入、发布目录、任务树、Job 值及节点类型六个独立消费者 | 6/6 通过；boundary-consumers.log |
| `python3 test/scripts/test_target_dependencies.py`；`python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 33 个正反例及实际生产目标、头闭包、链接、动态库检查通过；dependencies-final.log。初次缺少六个尚未构建的消费者，补建并执行后复验通过 |
| `run_external_acoustic_tests.py --global-root /home/ss/workspace/Global/models/fastAfModel --json-include /home/ss/.conan2/p/nlohmd014ef7748f4b/p/include --build-dir build/release --output build/verification/fastaf-consolidation/external-final`（隔离网络） | 新位置适配与入口桩重新编译；9 项协议测试、combined/control_execution 各 13 场景通过；external-tests.log 和 external-final/。新发布 inspect/verify 与真实 calculate 合同通过 |
| 独立 ASan/UBSan 树构建 core/thread_pool/executor；保留 detect_leaks、错误即停及原 BrpcLeak.supp | 3/3 通过，15.78 秒；asan-config/build/tests.log。Conan 共享依赖没有重新插桩 |
| 原核参考工具对迁移前后同一 Request.json 结果比较；读取两种 compile_commands.json；Global 五个关键文件摘要复核 | BTL1 逐字节一致；两构建均为 19 个直接源码、无 Global 构建依赖；50 个原核内部文件未变；Global 摘要相同。source-report.json、baseline.btl、after.btl、global-before.sha256 |
| LLVM18 改动入口及测试、Python 语法、`git diff --check` | 通过。外部桥原有两处符号比较诊断保留；DCP 适配及消费者按 -Werror 编译 |

组件包首次遇到现有端口占用；第二次使用映射 root 的隔离方式排除了端口占用，但导致 systemctl
只读查询失败，该次没有计为通过；debug-package-recheck.log 保留。最终采用仓库既有
`unshare -Ucn --keep-caps` 方式保持凭据，完整复验通过，未修改用户现有服务。

本轮没有全仓全量、TSan、ARM、多机实网或正式 Global/Scjs 业务验收；串行小网格精确比较不能替代生产数据全集验证。


## 2026-10-16：安装布局与独立日志通道

本轮调整安装归属和默认路径：原生 CLI 为 `tools/sqlite3`，插件配置、DCP 文件日志、载荷缓存、
声学输入快照、Model 包和 Model 身份目录归入 `plugins/<组件>/`；最终结果默认写入根目录 `result/`。
顶层清单、静态身份库、Platform 运维投影、部署工具与共享运行库继续由框架管理。
旧配置升级时原文复制到新配置目录，显式路径不改；冲突拒绝覆盖，失败回滚。普通卸载保留插件配置、
数据、日志、模型及 result。未搬动或清理宿主 `/opt/dcp`。

日志保持两条独立通道：各进程原有 spdlog 文件写入和轮转不变，插件模板日志位于自己的 logs；
stdout/stderr 由看门狗直接追加到顶层 `log/*.console.log`，systemd 和 manual 的看门狗输出同样落在
`log/watchdog.console.log`。未增加 sink、进程内捕获、转发线程、日志队列或看门狗轮转器。
旧启动缓存取得独占清理权后删除受管文件及空目录，活动 FileLease、未知文件和非受管目录仍保留。

证据位于 `build/verification/install-layout/`，环境为 Linux x86_64 Release。

| 实际命令与验证范围 | 结果 |
|---|---|
| `python3 scripts/run_tests.py release --regex`，选择 package_install、watchdog、deployment_control、dcpctl_status、dcpctl_output、start_stop、infra payload/log_macro/log_config、plugin_process_options、fast_acoustic_executor，`-- --parallel 2` | 11/11 通过；消费者重新编译，含初始化前 stdout、stderr、退出尾部捕获与活动读取租约保护；`tests.log` |
| `python3 scripts/run_tests.py release --regex '^(dcp_scripts_package_install_test\|dcp_platform_application_config(_command)?_test)$' -- --parallel 2` | 3/3 通过；包括新增配置迁移、同名冲突、迁移失败回滚及结果/插件目录保留；`config-and-migration.log` |
| `python3 -B test/scripts/test_generate_plugin_db.py` | 24 项通过，含 CMake 安装仅交付清单明确列出的 Model catalog；`registry.log` |
| `python3 scripts/build/package.py release` | 生成全量包，36 项唯一资产；`package.log` |
| `unshare -Ucn --keep-caps -- bash -lc 'ip link set lo up && python3 scripts/run_tests.py release --regex ^dcp_scripts_component_packages_test$ -- --parallel 1'` | 1/1、90.91 秒；真实安装、目录归属、CLI、声学计算、Model 导入与多实例、角色调整、升级、卸载/复装/purge；`installed-e2e.log` |
| `python3 test/scripts/test_watchdog_systemd.py --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz --evidence-dir build/verification/install-layout/systemd` | 独占、无网络、私有 cgroup 容器中真实服务验收通过；含顶层 console 日志、有限重启、cgroup 收尾、manual 迁移和升级；`systemd.log`、`systemd/report.json` |
| `clang-format-18 --dry-run --Werror`（本次 10 个手写 C++ 文件）、`git diff --check` | 通过 |

首次实包测试把输入快照目录误认为启动时必建，断言失败；按首次输入时创建的实现，改为实际计算后等待快照，
随后完整实包测试通过。未将初次失败或中途的统一日志采集方案作为最终通过证据。
新包 SHA-256：`6d00bd8a6d0d9cdab037703fc750e8fa0fbc6fc241f28233273bbcd70688f71e`。
未验证 Debug、aarch64、Sanitizer 或全仓；未提交、部署或发布。

## 2026-10-15：保留数据库后的不同构建重装

根因是内置 acoustic 使用工程版本作为完整发布版本，同为 1.6.1 的不同二进制在旧库中冲突。
现在由声学描述构造处统一生成 `<工程版本>+sha256.<程序完整摘要>`，包版本不变；
静态库保留旧发布并新增新构建，不改 Schema、不覆盖摘要或删除用户身份。Model 的发布规则不变。

证据位于 `build/verification/reinstall-release/`，使用 Linux x86_64 Release；实际安装仅作用于临时根，
看门狗测试在普通 UID 的独立 user/network namespace 内运行，未修改生产 `/opt/dcp` 或宿主服务。

| 实际命令 / 范围 | 结果 |
|---|---|
| `python3 -B test/scripts/test_generate_plugin_db.py` | 24 项通过；旧裸版本和两个新构建共存、重复登记幂等、同发布换摘要失败且数据库不变；`registry.log` |
| `python3 scripts/run_tests.py release --regex '^dcp_fast_acoustic_executor_test$' -- --parallel 1` | 构建并通过 1 个集成目标，新增不同构建版本及空摘要配置描述边界；`native-test.log` |
| `unshare -Ucn --keep-caps -- bash build/verification/dcpctl-output/run-component-tests.sh` | 真实包 1/1、91.01 秒；旧 1.6.1 绑定不同摘要，安装保留旧发布与现场身份、新插件就绪；随后默认卸载/复装/purge 通过；`component.log`、`component-LastTest.log` |
| `python3 scripts/run_tests.py release --regex '^dcp_platform_execution_plugin_release_catalog_test$' -- --parallel 1` | 1/1 通过；保留现有同语义版本不同构建不能同时在线的目录约束；`catalog.log` |
| `python3 -B build/verification/reinstall-release/inspect_package.py` | 归档校验和匹配，清单摘要等于包内原生程序实际摘要，发布版本包含完整摘要；`package.json` |
| `clang-format-18 --dry-run --Werror`（本次 3 个 C++ 文件）、`git diff --check` | 均退出 0 |

新归档 `build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz` 为 12,098,959 字节，
SHA-256 为 `87a37dc706e7f8c159a750cddb8e718132290b54595d838cbb59ea85fea30da3`。
须从新归档解包后执行 `sudo ./install.sh --prefix /opt`，旧解包目录不会自动获得修复。
本轮未验证 Debug、aarch64 或全仓，未发布或提交。

## 2026-10-15：HTTP 连接复用、短连接与 5 秒空闲回收

目标为同一 HTTP 端口支持 HTTP/1.1 串行复用及显式关闭，默认空闲期限改为 5000 毫秒；
正文接收绝对期限仍为 60000 毫秒。brpc 服务端渐进解析结束逐请求复位，客户端归池/短连接完成逻辑保留；
关闭响应先释放监听引用，Controller 与写队列保持完整发送尾部。未读正文拒绝和接收失败关闭连接。
Conan recipe 导出补丁，受控 source、精确 revision、Manifest 和 SHA256SUMS 同步刷新。
不增加代理、不启用重试，不承诺 HTTP pipelining 顺序；未部署或重启既有安装。

最终证据位于 `build/verification/http-keepalive/`，Release/Linux x86_64/GCC 15/brpc 1.18.0。

| 实际命令 / 范围 | 最终结果与证据 |
|---|---|
| `DCP_BUILD_JOBS=4 bash scripts/build.sh release` | 正式程序构建成功，`build.log` |
| `ctest --test-dir build/release --output-on-failure --parallel 1 -R '^(dcp_platform_api_(server\|service\|route)_test\|dcp_fast_acoustic_http_(combined\|control_execution\|multi_node)_test)$'` | API service/route 通过（`tests-final.log`）；server 最终通过 11.74 秒（`boundaries.log`）；声学三拓扑最终 3/3、31.51 秒（`acoustic-final.log`） |
| 真实 TCP 连接回归 | 同 socket 20 次普通/业务拒绝请求、HEAD、默认/显式复用、分段与 chunked、框架路由混用、HTTP/1.0 keep-alive；256 KiB 完整短响应后真实 EOF；未读正文拒绝后 EOF；默认 5 秒空闲及活动刷新；原有接收预算、超时、Stop 和结果尾部回归一并通过 |
| 真实声学复用 | 三种拓扑各在原始同一 TCP socket 上执行 12 次混合请求，其中 4 次真实计算，禁止重连，所有 BTL1 与基线逐字节相等 |
| brpc 消费者 | pooled/short 渐进响应各 4 次完整接收；`scripts/run_tests.py release --regex` 选择 transport、登记、offline verify/prepare，7/7、4.63 秒，`consumers.log`；Platform 配置 2/2，`config.log` |
| `python3 scripts/build/package.py release` | 生成全量 Release 包；包内 brpc 与修复 binary 的 .text 机器码段哈希一致（安装会 strip 并重写 RPATH），`package.log`、`package-report.json` |
| `unshare -Ucn --keep-caps -- bash -lc 'ip link set lo up; python3 scripts/run_tests.py release --regex ^dcp_scripts_component_packages_test$ -- --parallel 1'` | 安装后真实进程及 HTTP 声学端到端测试 1/1、90.62 秒；独立网络/用户命名空间，`installed-e2e.log` |
| `bash .offline-env/verify.sh`、`clang-format-18 --dry-run --Werror`、`git diff --check` | 通过；离线分发 16 个 recipe/source 归档，`offline-final.log` |
| `node build/verification/http-keepalive/VerifyCollections.cjs` | 两个集合各 11 请求，JSON/脚本语法及默认复用、显式短连接检查通过；保留数值表格；该项不是 Postman 原生 UI 执行证据 |

未执行 Debug、Sanitizer、全仓测试、aarch64 或跨机器验证；无发布、提交或既有安装变更。
源码与安装包整改已完成，用户当前服务需升级到新包才生效。此前短连接声明整改由本节替代，旧节保留历史复现证据。

## 2026-10-15：CLI 可读输出、插件 ID 与列宽

`dcpctl` 默认输出中文摘要和表格，操作只反馈结果；显式 `--format json` 保留原结果字段与层级，
stdout 恰好一个 JSON 文档。展示参数不进入 IPC，底层普通成功输出归口到命令出口，告警与诊断使用 stderr。
四类查询支持 `--verbose`；守护入口仍使用日志。权限策略保持不变，权限不足时给出正确引用参数的 sudo 命令。
表格同时列实例名、组件、插件 ID、启用、状态、PID；中文/全角字符按显示宽度排版，数字右对齐、列间两空格，
不截断长 ID。Model 和声学的原生 `--describe_config` 补充插件 ID，描述不加载模型或查询静态库，
人类视图据此展示当前配置选择，不使用实例名或运维投影推测身份，不改变监督器协议或运行状态。

证据位于 `build/verification/dcpctl-output/`，环境为 Linux x86_64、WSL Ubuntu 26.04、Python 3.14。
真实包测试使用普通 UID 的独立 user/network namespace 与临时安装根；systemd 使用独占、无网络且完成后移除的容器。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `unshare -Ucn --keep-caps -- bash build/verification/dcpctl-output/run-tests-isolated.sh` | 选择 8 项，7 项通过；包括输出合同 15、部署合同 21、安装卸载合同 82 及原生 Model 描述测试；实包消费被并行新增 HTTP 测试的 `HTTPConnection` 上下文用法阻断，未作为通过；`release-tests.log`、`initial-LastTest.log` |
| 首次实包复验 | HTTP 用法由原改动修正后，双 Model 显示通过，但停止新增实例后即时计算返回连接失败；保留现场及日志，不作为通过；`component-recheck.log`、`second-LastTest.log` |
| `unshare -Ucn --keep-caps -- bash build/verification/dcpctl-output/run-component-tests.sh` | 多实例显示移至既有计算/维护场景之后，随后统一整套卸载；最终实包消费 1/1、90.87 秒；`component-final.log`、`final-LastTest.log` |
| 真实双 Model 显示 | `model_node`、`model_node02` 同时运行并分别展示相同 `model.propogation.1`；状态和插件列表 ID 均正确、详细信息可读，默认卸载/复装/purge 通过 |
| `python3 -B test/scripts/test_watchdog_systemd.py --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz --evidence-dir build/verification/dcpctl-output/systemd` | 真实服务验收通过；默认表格含 `dcp.acoustic`，显式 JSON 可解析；UID/GID 65534 的状态命令退出 1、stdout 空、提示正确 sudo 命令；`systemd-tests.log`、`systemd/report.json`、`systemd/permission.txt` |
| `python3 build/verification/dcpctl-output/inspect_package.py` | 归档 CLI/安装模块与最终源码一致，仍为 5 个 Python 工具模块，校验和匹配；`package-content.json` |
| `clang-format-18 --dry-run --Werror src/plugins/model/ModelMain.cpp src/plugins/FastAcoustic/src/FastAcousticMain.cpp`、`git diff --check` | 均退出 0 |

当前 Release 归档为 12,098,534 字节。未操作生产安装、宿主服务、发布或提交；未验证 Debug、aarch64 或全仓。
范围外记录（P2）：新增多实例场景中，停止第二个同 ID Model 后的一次即时计算连接失败，可能涉及停止后的目录/连接收敛；
本轮未诊断或修改此业务时序，也未通过重试计算掩盖。新增显示验收独立安排在整套卸载前，建议另行复现和评估。
并行的 HTTP/brpc 改动均保留，不属于本次 CLI 整改。

## 2026-10-15：整套卸载命令

新增 `dcpctl uninstall [--purge]`。默认停止整套部署并确认真实退出，清理所属 systemd 服务、开机入口、
命令软链接及所有组件清单中正文和权限均未修改的运行资产；保留配置、数据库、模型、数据、日志、run、
改动或未登记文件及目录。删除安装清单与状态，保留两种锁文件，之后可重新安装并使用原有配置和数据库。
`--purge` 显式清除整个已验证安装根，不跟随目录软链接，并拒绝系统目录、挂载点及内部挂载。
停机在锁外等待，文件清理持看门狗单例锁与生命周期锁；服务和入口变化均复核归属，失败回滚不覆盖其他安装。
purge 先隔离安装根再清理，最终清理失败报告残留目录，不把已卸载状态描述为回滚成功。

证据位于 `build/verification/bundle-uninstall/`。未更改宿主安装或服务；真实包使用普通 UID 的独立
user/network namespace 和临时安装根，真实 systemd 使用既有镜像创建的独占无网络容器，完成后移除容器。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `python3 -B test/scripts/test_package_install.py` | 最终 82/82；覆盖默认保留及重装、purge、外链/挂载/系统目录、双锁、其他安装接管入口、服务及文件失败回滚；`install-contract.log` |
| `unshare -Ucn --keep-caps -- bash build/verification/bundle-uninstall/run-package-tests.sh` | 非空选择安装合同、部署合同和真实包消费，最终 3/3、98.90 秒；内部部署合同 21 项；`release-tests.log`、`final-LastTest.log` |
| 真实 Release 包消费 | 从包外 PATH 入口默认卸载，旧 PID 全退出；配置、数据库、模型、改动资产、未登记文件及外链保留；复装成功后从入口 purge，安装根消失、根外哨兵不变 |
| `python3 scripts/run_tests.py release --regex '^dcp_scripts_(dcpctl_status\|start_stop\|watchdog)_test$' -- --parallel 1` | 3/3、11.53 秒；`supervision-tests.log` |
| `python3 -B test/scripts/test_watchdog_systemd.py --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz --evidence-dir build/verification/bundle-uninstall/systemd` | 真实 systemd 通过；进程及 cgroup 收敛，服务定义、开机链接、命令入口消失，LoadState=not-found，配置和数据库保持；`systemd-tests.log`、`systemd/report.json` |
| `python3 build/verification/bundle-uninstall/inspect_package.py` | 当前归档包含最终卸载实现，5 个工具模块、12 个库实体和 6 个 SONAME 链接；正文与当前源码一致、校验和匹配；`package-content.json` |
| `git diff --check`、`bash -n scripts/deploy/dcpctl` | 退出 0 |

本轮 Release 归档为 12,093,719 字节；旧安装需使用新包升级后才有新命令。未执行真实生产卸载、
Debug、aarch64、全仓测试、发布或提交；当前工作区中的 HTTP 修复及其独立验证记录均保留。

## 2026-10-15：HTTP 短连接声明与 Postman 交替断连

用户在正式安装的 HTTP v4 上观察到一次成功、一次 `socket hang up`。以 Node.js HTTP Agent
向现有安装根之外的 `127.0.0.1:8710` 发起只读请求，保留连接时 8 次中 4 次 200、4 次
`ECONNRESET`，失败均发生在复用 socket；显式 `Connection: close` 时 8/8 为 200。
探针、目录、详情与指标均在同一主机复现；没有重复提交真实计算或重启现有安装。

brpc 1.18 渐进接收按短连接管理 socket，DCP 先前只在计算结果、路由和头阶段拒绝时声明关闭，
普通响应没有关闭声明。现在在 WriteResponse 统一写入关闭头，保持完整正文和实际发送尾部资源合同；
不使用 Controller::CloseConnection 代替完整响应，也不声称该响应头会使服务端立即主动发送 FIN。
Postman 集合同时显式发送关闭头，保留内嵌物理输入和数值表格，兼容尚未更新的安装程序。

证据位于 `build/verification/http-connection-close/`。现有 Release 配置为 Linux/x86_64、GCC 15、brpc 1.18。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `node build/verification/http-connection-close/ProbeHttpConnections.cjs keep-alive 8710 build/verification/http-connection-close/installed-keep-alive.json` | 4/8 为 200，另外 4 项复用连接时 socket hang up；脚本退出 0 仅表示采样完成，不代表请求全部成功 |
| 同脚本改为 `close`，输出 `installed-close.json` | 8/8 为 200，均不复用 socket，响应含关闭头；脚本退出 0 |
| 新增 GTest `HttpServerTest.OrdinaryResponsesDeclareConnectionCloseForKeepAliveRequests`，在修复前二进制运行 | 退出 1；探针、目录、详情、指标及普通业务错误共 5 个缺头断言失败，见 `before-test.log` |
| `cmake --build build/release --target dcp_platform_api_server_test dcp_platform_api_service_test dcp_platform_api_route_test dcp_platform_timing_fixture dcp_fast_acoustic_plugin dcp_fast_acoustic_local_reference --parallel 4` | 修改实现及相关消费者构建退出 0；随后正式 `dcp_platform` 重新链接退出 0 |
| 下列 CTest 命令 | 6/6，32.47 秒；含新增回归、头阶段 415 关闭声明、完整 BTL1 与声学三拓扑，见 `after-tests.log` |
| `clang-format-18 --dry-run --Werror src/platform/api/HttpServer.cpp test/platform/api/unit/HttpServerTest.cpp`、`git diff --check` | 均退出 0 |

```bash
ctest --test-dir build/release --output-on-failure --parallel 1 \
  -R '^(dcp_platform_api_(server|service|route)_test|dcp_fast_acoustic_http_(combined|control_execution|multi_node)_test)$'
```

本轮没有替换或重启用户正在运行的安装。源码修复需要重新编译安装才生效；集合请求头可立即兼容现有服务。
未运行 Debug、全仓测试、Sanitizer、跨机器网络或全仓静态分析。最初受限工具环境到 localhost 的连接超时，
改用获准的宿主只读请求后才得到上述真实证据；最初 Bash 包装的退出码转义错误已以直接调用旧二进制重跑替代。

## 2026-10-15：脚本按功能归并为 21 文件

已完成用户批准的结构，`scripts/` 从本阶段基线 34 文件减至 21 文件，部署目录为 10 文件。
目标是减少重复入口、临时交接和模块间跳转，同时保留完整构建、测试、打包、安装和监督能力。
非目标是改变 C++17、线上协议、数值算法、Schema 8 或安装包格式；已有格式 4、父目录 prefix、
命令软链接、模板兼容、原生 SQLite 与插件产物命名等并行工作保留，不计为本轮成果。
用户选择“本任务先处理其余模块”后先完成独立模块；确认并行任务结束、保存最新部署快照与旧实包后，
继续完成部署归并。未提交、推送、发布或操作宿主安装与服务。

五项改进的缺陷证据、结果与验收：

| 项目 | Before 与实际维护成本 | After 与修改文件 | 验收及边界 |
|---|---|---|---|
| 依赖工具 | prepare_dependencies.sh、prepare_source_cache.sh、prepare_offline_bundle.py、read_version.py 分散维护 Conan 选择、缓存和版本调用 | 统一为 `build/dependencies.py` 的 prepare/source-cache/offline-bundle/version；同步 build/bootstrap/Docker/CI 和文本校验和 | build_delivery、离线校验/引导/分发合同及正式默认 Release 构建通过；原 profile/缓存语义保持 |
| 构建、测试与质量入口 | verify.sh 纯转发，package.sh 重复校验；run_tests.sh 通过嵌入 Python 和三个临时文件交接选择结果 | 直接执行 `verify.py`、`build/package.py`、`run_tests.py`，删除三个旧 Bash 入口；同步 CI、AGENTS 和现行命令 | verify 15/15、选择合同 16/16、真实包与完整脚本集通过；保留原退出码、消费者选择和 XML 清理范围 |
| 开发启动 | 两个启动器重复处理配置、环境、构建模式和前台执行 | 合为 `dev/run.sh`，调用既有 setup-host-env.sh；保留 Platform 默认配置和插件显式实例配置 | 开发入口 9/9，覆盖默认/Release、相对路径、参数拒绝和前台退出；不引入后台监督 |
| 静态目录与迁移 | 生成器、登记器与现役 Schema 规则分散；v7 独立模块仅被迁移器使用 | `deploy/plugin_registry.py generate/register` 集中现役规则；v7 冻结规则并入 `migrate-plugin-db.py`，删除三个旧文件 | 目录/迁移 23/23，多来源 catalog、1 MiB 登记边界和失败事务均覆盖；不改 Schema |
| 部署职责 | 安装意图/PID 文件、有效编排/CLI 分散；旧直接启停与 Watchdog 并存，daemon 另有包装 | `deployment_state.py` 合并共享规则、保留独立持久结构；Model 导入归 component_manager；有效命令/配置/维护及daemon装配归 process_control；watchdog 仅监督/IPC并接收注入，删除四个旧文件 | Watchdog 37/37、控制/身份/状态/安装 93/93；实包及消费者通过。运行包仅五个 Python 模块，迁移器不交付；新旧服务归属均识别 |

部署依赖为 process_control → component_manager/watchdog → deployment_state，底层不反向导入命令层。
PID 身份、短文件锁/安全路径/清单、安装关键行为与监督状态机逐函数 AST 核对，归并没有引入新状态、
继承层或纯转发模块。systemd 和 manual 共用 `dcpctl watchdog run` 装配，仍分别维护安装意图与实际进程事实。
源码入口文档的独特内容迁入 `docs/reference.md`，删除 scripts/README.md；部署专用 README 保留。

证据位于 `build/verification/scripts-functional-consolidation/`。`before/` 与 `deploy-before/` 保存分阶段快照；
`script-structure.json` 是准确的 34→21 清单，`workspace.diff` 是基线至当前完整工作区对比，可能包含并行修改，
不作为本任务独占补丁。最终正式构建及测试：

| 实际命令 / 范围 | 结果 | 证据文件 |
|---|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh release` | 退出 0，24.01 秒；默认离线引导、依赖、CMake 与 Ninja 全链路成功 | `release-build.log` |
| `unshare -Ucn --keep-caps -- bash build/verification/scripts-functional-consolidation/run-release-scripts-isolated.sh`，内部为 `./scripts/run_tests.py release --suite scripts -- --parallel 1` | 非空选择 17/17，137.64 秒；独立网络和临时安装，输入摘要无变化 | `release-scripts.log`、`release-scripts-LastTest.log`、`release-scripts-result.json` |
| 完整集中的真实包消费 | 父目录/命令入口、五模块包边界、安装升级、SQLite、Model 导入、组件装卸、Model 进程链路及三种声学拓扑通过；82.29 秒 | 上述 LastTest 中 component_packages |
| `./scripts/run_tests.py release --regex '^dcp_model_cli_test$' -- --parallel 1` | 1/1，0.64 秒 | `model-cli.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、实际头依赖、独立测试链接及动态库检查通过 | `dependency-guard.log` |
| Python AST、全部脚本 Bash 语法、`git diff --check` | 通过；新直接执行入口为 0755，Python 仅用标准库，无新增 pip 依赖 | 结构复审与最终静态核查 |
| `./.offline-env/verify.sh` | 16 个 recipe/source 归档、78,227,880 字节通过；仅同步改动文本的校验项 | 静态分发复核 |

真实 systemd 使用既有 `dcp-watchdog-systemd:26.04` 镜像和本次随机命名的独占容器，
`--network=none --cgroupns=private`，结束后只回收本次容器，不操作宿主服务。

| 实际命令 / 范围 | 结果 | 证据文件 |
|---|---|---|
| `python3 -B test/scripts/test_watchdog_systemd.py --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz --evidence-dir build/verification/scripts-functional-consolidation/systemd` | 通过，16.90 秒；唯一 root 服务、真实声学计算、有限重启、READY、cgroup 实际收尾、systemd→manual 及无 flag 升级保留 | `systemd.log`、`systemd/report.json` |
| 另一个同配置容器内 `python3 /evidence/consumer.py`，依次安装 deploy-before 旧实包和最终新实包 | 通过；旧七模块/daemon 包升级到五模块/dcpctl 包，旧代全部退出，退役模块及包装实际删除，命令软链接与就绪状态保留 | `old-to-new-upgrade/consumer.py`、`consumer.log`、`report.json`、`container.json` |

此前独立模块 8 组最终复验覆盖 127 项：126 通过，1 项因缺少原有 Debug toolchain 的 CMake 故障注入跳过。
完整 Release 集仍有这一内部跳过，不把它计为 Debug 已验证。逐组日志为 dev-entrypoints-final、verify-final、
test-selection-final、build-delivery-final、offline-verify-final、offline-bootstrap-final、offline-bundle-final、registry-final。
部署补充的 130 项日志为 deploy-watchdog-tests、deploy-control-install-tests；结构复审见 deploy-structure-review.json。
最终包格式 4、36 项唯一资产、12,091,988 字节；五个运行模块与 ExecStart 模板已从实际归档复核，
摘要及明细见 `final-package.json`。

剩余边界：用户外部脚本如调用已授权退役的旧入口，需迁移到上表命令；仓库现行调用已同步。
离线分发沿用发布前预检、末尾逐文件替换的边界，不声明整目录事务。构建仍输出现有 Conan profile detect
及第三方 recipe 弃用提示，本轮未改变编译器/profile策略。未补建 Debug、aarch64、全仓 C++ 测试或 Sanitizer；
这些结果不从历史记录继承。

## 2026-10-15：插件二进制统一使用 dcp_plugin_ 前缀

首次构建和实包结果来自含其他未提交脚本改动的原工作区；独立提交快照的定向验证另记于本节末尾。

正式产物为 `dcp_plugin_acoustic`、`dcp_plugin_model`；CMake 目标、安装组件和逻辑身份保持。
构建输出、安装清单、Model 导入、开发/容器入口及现行文档使用新名称。真实包清单与文件均核对，
不包含旧名称的插件程序；开发/容器入口同时验证旧名称被拒绝。

实际命令：

```bash
cmake --build build/release --parallel 3 --target dcp_fast_acoustic_plugin dcp_model
python3 scripts/run_tests.py release --regex '^(dcp_scripts_(build_delivery|dev_entrypoints|deployment_control|watchdog|package_install|component_packages|start_stop|dcpctl_status)_test|dcp_model_cli_test)$' -- --parallel 1
```

Release 两个插件构建成功；上述 9 项选择中 8 项通过，实包测试首次被宿主 `8720` 已有监听阻塞。
补充旧名拒绝断言后，以 `--regex '^(dcp_scripts_(build_delivery|dev_entrypoints|component_packages)_test)$'`
重跑时两个入口合同均通过；用户命名空间中的实包测试被 systemd 访问阻塞。
随后以 root 只建立独立网络命名空间、启用其 loopback，再用 `runuser -u ss` 执行：

```bash
python3 scripts/run_tests.py release --regex '^dcp_scripts_component_packages_test$' -- --parallel 1
python3 build/verification/plugin-prefix/smoke.py
```

完整实包测试仍未通过：60.91 秒，在 `test_standalone_e2e.py` 双执行节点的 `only_candidate`
等待处超时，未修改该节点退出/投影逻辑。此前已通过实包安装、新名声学启动/计算和库依赖核验。
针对改名的补充实包验证成功：声学 combined/control_execution/multi_node 三拓扑、Model
combined/单执行节点的两种 ABI 与错误 17，以及 `dcpctl plugin import` 调用新程序 inspect、复制与登记。
失败日志保留在 `build/verification/plugin-prefix/package-test.log`，补充脚本仅位于该临时证据目录。
另有 9 个 Python 和 4 个 shell 文件语法检查及 `git diff --check` 通过。
本轮未执行 Debug、aarch64 或 Docker 镜像运行验证，未操作生产安装根或发布。

提交阶段以 HEAD 为基线，仅提取名称、路径、文档和对应断言；其他任务的脚本合并与包格式变更未纳入。
隔离源码为 `build/verification/plugin-prefix/commit-source/`，实际执行：

```bash
python3 build/verification/plugin-prefix/commit-source/test/scripts/test_build_delivery.py
python3 build/verification/plugin-prefix/commit-source/test/scripts/test_dev_entrypoints.py
```

交付合同 22 项中 21 项通过、1 项按环境条件跳过；开发入口 5/5 通过，合计 26 项通过、1 项跳过。
独立快照未重跑全量构建及安装回归，不将原工作区结果视为该快照的全量验证。


## 2026-10-15：实例模板恢复 example.yaml

源码及交付包的 acoustic/model 模板统一恢复 `example.yaml`，安装器优先读取该模板，
兼容只有 `plugin.yaml` 的旧包。两种文件名均不参与实例发现及旧部署启用意图迁移。
Model 导入说明补充了解压目录输入、`models/<导入名>/` 落盘以及单独创建实例配置的步骤。

实际命令：

```bash
python3 scripts/run_tests.py release --regex 'dcp_scripts_.*(package_install|deployment_control|dcpctl_status|plugin_db)_test' -- --parallel 1
git diff --check
```

4/4 个 CTest 测试通过，18.43 秒；空白检查通过。安装合同包含新模板生成默认声学实例、旧模板回退、
Model 不自动生成实例及两种模板名的发现排除。CMake 已重新生成，两类安装规则均指向 `example.yaml`。
未重打完整交付包，未执行 `component_packages` 实包消费或完整回归；没有部署或发布。

## 2026-10-15：安装父目录、命令入口与运行库版本链接

`install.sh --prefix` 改为安装父目录，默认 `/opt`，实际安装根为 `/opt/dcp`。root 默认创建
`/usr/local/bin/dcpctl -> <安装根>/bin/dcpctl`，普通用户默认使用 `~/.local/bin/dcpctl`；支持
`--command-dir` 并在升级时沿用。入口冲突在停旧服务前拒绝，链接更新与安装文件、状态、数据库一起回滚。
命令入口解析自身软链接定位安装根。当次验证的实例模板为 `plugin.yaml`，发现逻辑兼容跳过 `example.yaml`；
当前模板命名已恢复为 `example.yaml`，验证范围见下文。
运行库保留真实版本实体与必要的 SONAME 相对链接，实体权限全部为 `0755`。

证据位于 `build/verification/install-layout/`。当前 Release 实包测试在独立 user/network namespace 内
保留普通用户 UID，临时目录安装、manual 看门狗及独立命令目录均与生产安装隔离。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `python3 scripts/run_tests.py release --regex '^dcp_scripts_(package_install\|component_packages\|deployment_control\|watchdog\|dcpctl_status\|start_stop\|plugin_db)_test$' -- --parallel 1`，首次隔离执行 | 目录、状态、启停、看门狗、部署编排 5 项通过；另外 2 项因 namespace 映射为 root 后不能访问宿主 systemd 而失败，未作为通过；`release-tests.log`、`initial-LastTest.log` |
| `unshare -Ucn --keep-caps -- bash build/verification/install-layout/run-install-tests-isolated.sh` | 保留 UID 后，安装合同与真实包消费最终 2/2，88.68 秒；内部 57 项安装合同全部通过；`release-install-tests.log`、`final-LastTest.log` |
| Release 实包消费 | 父目录只新增 `dcp/`，入口从含空格的独立 PATH 目录正确定位，升级沿用入口；默认端口冲突收尾、SQLite 只读查询、Model 导入、三拓扑计算及组件事务均通过 |
| `python3 build/verification/install-layout/inspect_package.py` | 39 项唯一资产、37 个普通文件、12 个库实体全部 `0755`、6 个有效相对 SONAME 链接；无重复正文、旧模板及许可目录，SHA-256 匹配；`package-content.json` |
| `git diff --check`、`bash -n scripts/deploy/install.sh scripts/deploy/dcpctl` | 退出 0 |

最终 Release 归档为 12,095,176 字节。未在真实 `/usr/local/bin` 创建入口，未操作 `/opt/dcp`、
宿主服务或发布；root 默认入口选择由合同测试覆盖，真实 systemd 安装未在本轮验证。
未补建缺失工具链的 Debug，也未执行全仓或 aarch64 验证。

## 2026-10-15：原生 CLI、紧凑组件清单与多源目录

按用户确认，安装包只保留原生 `bin/sqlite3`，在安装副本设置 `$ORIGIN/../lib` DT_RPATH，
移除启动脚本和 `tools/sqlite3`，共用唯一 SQLite 库。安装包移除整个 `share/licenses/`；
源码与依赖缓存的许可原文不变。打包使用 patchelf 0.18.0，本次将官方 Ubuntu 包解压到
`build/package-tools/usr/bin`，未修改宿主系统，工具不随运行包交付。

全量包格式 4 的根索引独占 build 与文件摘要/权限；组件格式 2 只记录路径归属与必要插件信息。
三份组件清单分别为 890、1327、683 字节，安装后的清单只保留归属和插件定位。
旧格式 2/3 包继续可读，升级、共享文件保护、定向卸载重装与失败回滚合同保持。
CMake 安装与构建/安装导入共用 catalog_paths，支持同一行多个 JSON 源，按名单精确安装。

证据位于 `build/verification/compact-package/`，环境为 Linux x86_64、WSL Ubuntu 26.04。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `cmake -S . -B build/release` | 最终配置成功；`release-configure.log` |
| `./scripts/run_tests.sh release --regex '^dcp_scripts_(package_install\|component_packages\|generate_plugin_db)_test$' -- --parallel 1` | 实际非空选择安装合同和实包消费 2/2，82.13 秒；`generate_plugin_db` 不是注册测试名，多源合同由下行正确选择独立覆盖；`release-tests.log` |
| `./scripts/run_tests.sh release --regex '^dcp_scripts_(plugin_db\|package_install)_test$' -- --parallel 1` | 最终 2/2，5.16 秒；内部 20 项目录合同与 45 项安装合同通过，含真实 CMake 多源安装、未列源排除、patchelf 缺失/失败及旧包兼容；`final-contract-tests.log` |
| Release 实包消费 | 单一原生 CLI、相对 RPATH、无预设库路径的数据库查询、许可目录不存在、精简已安装清单，以及三拓扑计算、安装升级和定向装卸全部通过 |
| `python3 build/verification/compact-package/inspect_package.py` | 格式 4、33 项唯一资产、37 个普通文件、12 个运行库，无重复正文且 SHA-256 匹配；`package-content.json` |
| `git diff --check` | 退出 0 |

Release 归档为 12,092,461 字节。Debug 目录当前缺少 Conan 工具链与程序，本轮 Debug 配置失败，
未将旧 Debug 结果作为新包证据；本轮生成的失败缓存保存在 `debug-failed-configure-cache.txt`，
不占用后续 Ninja 配置。未执行全仓、aarch64 或 systemd 容器验收，未操作生产安装根或发布。

## 2026-10-15：脚本精简与逐文件合理性审查

本轮从当前工作区的 `scripts/` 42 文件、6041 物理行出发，删除用户明确授权的 7 个文件：
`check-plugin-framework.sh`、`dev/run-all-plugins.sh`、`deploy/start.sh`、`deploy/stop.sh`、
`deploy/uninstall.sh`、`deploy/systemd/dcp-platform.service`、`deploy/systemd/dcp-plugin@.service`。
专项测试和依赖守卫的等价命令保留在 `scripts/README.md`；旧安装的服务停用迁移逻辑保留。
本轮删除后为 35 文件，其中 31 个代码文件、2 个 README、1 个 Dockerfile、1 个 systemd unit；
物理行数受并行修改影响，不作为最终精简量。
35 是本轮删除后的数量，不是已经证明的最小必要数量。
随后并行工作移除了 `deploy/sqlite3` 包装并改为直接安装原生 CLI，当前目录为 34 文件；
这一次额外删除不计为本轮精简成果，以下仍逐项保留最初 35 个审查对象。

另清理三处实际冗余：默认构建本地 recipe 导出从两轮共 4 次减到一轮 2 次；
watchdog 直接延迟调用维护处理器，删除 CLI 模块纯转发和 `inspect`；删除打包器未使用的组件集合。
除已授权退役的入口/模板外，现行命令参数、协议、持久结构、监督锁边界、数值算法和依赖保持；
未新增运行模块或状态。
用户已有及并行改动均保留。修改前副本与当前工作区的对比保存在
`build/verification/scripts-simplification/workspace.diff`，其中可能包含并行变更，不作为本轮独占补丁。
收尾时发现打包格式 4、安装器及数据库测试的并行更新；这些不属于本轮精简，不能用此前结果证明其通过。

逐项审查的“保留”表示当前能力/边界有实际价值，不表示该文件永远必须独立；有消费者也不自动证明拆分合理。
完整机器可读记录为同证据目录的 `audit.json`，已与实际 35 文件集合核对，无遗漏。

| 文件（相对 scripts/） | 实际作用及消费者 | 判定 | 独立理由或后续处理 |
|---|---|---|---|
| `README.md` | 入口索引及开发命令；现行开发说明 | 可收敛 | 部署正文与 docs/reference.md 重复，可缩为索引；独特开发命令迁移后也可退役 |
| `build.sh` | CI/verify 的 Conan→CMake→Ninja 构建入口 | 保留并已精简 | 环境和模式编排有独立职责；已消除自举后第二轮 recipe 导出 |
| `run_tests.sh` | CI/verify 的测试选择、消费者构建、XML 与空选拒绝 | 保留职责，整理实现 | 内嵌 Python 与三份临时文件可统一到单程序，需保留现行参数及失败语义 |
| `verify.sh` | CI 和文档使用的 Python 启动包装 | 可退役 | 仅 exec；verify.py 已可执行，迁移公开命令后可删，不是必须独立 |
| `verify.py` | LLVM 版本、源码范围、编译数据库及 quick/full 质量政策 | 保留 | 维护真实检查政策，不能由简单 shell 转发替代 |
| `build/generate_plugin_db.py` | 源码开发的静态库创建/更新、校验和原子替换 | 保留 | 安装器另管文件事务；登记器只修改既存库，身份规则已共享 |
| `build/package.py` | 按 CMake 安装声明生成 ELF/资产清单及唯一全量归档 | 保留并已精简 | 制品生成与目标环境安装不同；已删未用 COMPONENTS 集合 |
| `build/package.sh` | 公开打包命令及中文参数诊断 | 可变薄或退役 | 参数校验与 Python argparse 重复；统一中文帮助并迁移公开调用后可删除包装 |
| `build/prepare_dependencies.sh` | 构建、自举、Docker、CI 共用 recipe 版本检查及登记 | 保留 | 独立共享规则避免各入口重复；尚有离线生成器 recipe 列表重复维护点 |
| `build/prepare_fastaf_source.py` | CMake 配置时校验源码闭包、SHA 及精确补丁 | 保留 | 独立的外部源码边界；内联 CMake 或普通 patch 无法等价替代 |
| `build/prepare_offline_bundle.py` | 指定缓存的精确依赖图→入库 recipe/source 清单 | 保留 | 不联网编译、不含 binary；与完整缓存中转输入输出不同 |
| `build/prepare_source_cache.sh` | Docker 所用的完整依赖缓存编译、导出及校验和 | 保留 | 包含 binary 且可能联网编译，与入库源码分发不同；名称文案可澄清 |
| `build/read_version.py` | 缓存和 Docker 两入口共用严格 VERSION 校验 | 保留 | 15 行包含实质文件名边界规则，内联两处会复制规则 |
| `build/verify_aarch64.Dockerfile` | ARM 原生/仿真依赖重建及实际消费者验证环境 | 保留 | 区别于生产镜像；Conan 版本硬编码是待统一问题 |
| `ci/check-aarch64-artifacts.py` | ARM Docker 调用的实际 ELF、ldd 与 HTTP 消费者核验 | 保留 | 验证目标机运行闭包，区别于打包时 ELF 元数据检查 |
| `ci/check-target-dependencies.py` | CI/verify 的目标禁链、头依赖、独立测试链接守卫 | 保留 | 架构隔离规则与格式编排变化原因不同，不宜塞入 verify.py |
| `deploy/README.md` | 安装事务、监督、升级及停止合同说明 | 保留 | 当前部署专门说明；与入口索引区分，重复正文宜单一维护 |
| `deploy/component_manager.py` | 安装/在线组件维护的资产归属及文件/SQLite 回滚事务 | 保留 | 完整文件事务边界，与暂停进程和恢复的运维编排不同 |
| `deploy/dcp-watchdog` | systemd/manual 启动长期运行监督器的入口 | 保留 | 稳定 daemon 进程入口，与发命令的 dcpctl 生命周期不同 |
| `deploy/dcpctl` | 安装后管理命令入口，定位 prefix 并透传参数/退出码 | 保留 | 安装位置适配有实际意义；不复制管理实现 |
| `deploy/deployment_control.py` | 在线/离线分派、角色/启用变更、维护暂停及恢复 | 保留，整理调用方向 | 与文件事务/进程监督不同；元数据发现反向调用仍可收敛 |
| `deploy/install.sh` | 解包后安装前的自包含入口 | 保留 | 不能依赖尚未安装的 prefix/bin/dcpctl |
| `deploy/installation_state.py` | 安装身份与启用/卸载意图的校验、原子保存 | 保留 | 安装/维护/监督共用持久不变量，不等同于 daemon 运行状态 |
| `deploy/legacy_registry_v7.py` | 迁移器唯一使用的冻结 v7 旧结构校验 | 独立性弱 | 可内联迁移器但只减少文件和跳转；必须保留不同于 v8 的规则，单为计数不实施 |
| `deploy/migrate-plugin-db.py` | 旧库审核映射、副本迁移、备份、原子替换与 WAL 收尾 | 保留 | 现行参考和回归覆盖的升级能力；取消属于持久化兼容决策 |
| `deploy/plugin_registry.py` | 安装/Model 导入/生成/迁移/登记共用 v8 目录规则 | 保留 | 多消费者共用的身份和不可变发布规则，避免各入口自行校验 |
| `deploy/process_control.py` | CLI、目标发现、只读投影及 Model 导入 | 保留，内部仍需收敛 | 已删纯转发；旧直接启停仅测试使用，应先迁移回归再删 |
| `deploy/process_record.py` | 安装/管理/监督共用 PID、启动时间和程序身份值规则 | 保留 | 区分同一存活进程与允许发信号的受管进程，维护实际安全不变量 |
| `deploy/register-plugin.py` | 指定既存库与 descriptor 的事务登记；Model/声学/系统测试使用 | 保留 | 支持 Builtin 和隔离库；不等同于包含复制/inspect 的 Model import |
| `deploy/sqlite3` | 最初为原生 SQLite CLI 适配本进程 lib 路径 | 随后由并行工作移除 | 并行 CMake 已改为直接安装原生 CLI；本轮不恢复该包装 |
| `deploy/systemd/dcp-watchdog.service` | OS 级 daemon READY、重启限流、cgroup 收敛 | 保留 | 声明式服务政策，与 Python 内部子进程监督互补 |
| `deploy/watchdog.py` | 实际拥有子进程句柄、READY、退出、限流与 IPC | 保留并已精简 | 状态机集中维护所有权；已直达维护处理器，去掉无业务转发和 inspect |
| `dev/run-platform.sh` | 前台运行 Platform，提供默认配置 | 可合并 | 与插件启动可统一，但需要迁移现行开发参数；不会凭空省掉行为 |
| `dev/run-plugin.sh` | 前台运行明确插件与实例配置 | 可合并 | 可与 Platform 启动合一；不能移入拥有监督/持久意图的部署 dcpctl |
| `dev/setup-host-env.sh` | 交互 shell 和两个开发入口共用构建运行环境 | 保留 | source 修改调用者环境/目录，独立 Python 子进程无法等价替代 |

验证环境为 WSL Ubuntu 26.04、Linux x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1、Python 3.14。
实际证据均位于 `build/verification/scripts-simplification/`。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| 新增 fresh-build 导出次数断言，清理前运行 | 实际 4 次而预期 2 次，断言失败；不作为通过 | `duplicate-export-before.log` |
| `python3 -B test/scripts/test_build_delivery.py BuildOutputTest` | 8/8；覆盖默认、外部环境、显式 cache 恢复顺序和失败传播 | `build-output.log` |
| `python3 -B test/scripts/test_offline_bootstrap.py` | 17/17；真实自举准备、精确 revision、隔离与回滚合同 | `offline-bootstrap.log` |
| `python3 -B test/scripts/test_watchdog.py` | 34/34；READY、代次、限流、退出回收和维护并发 | `watchdog.log` |
| `python3 -B test/scripts/test_deployment_control.py` | 14/14；维护与配置事务、在线/离线选择 | `deployment-control.log` |
| 下列外部环境构建命令 | 退出 0，Release 正式生产构建 | `release-build-existing-environment.log` |
| `./scripts/run_tests.sh release --suite scripts --regex '^dcp_scripts_(start_stop\|package_install\|component_packages\|dev_entrypoints)_test$' -- --parallel 1` | 并行变更前 4/4，83.06 秒；含真实完整包安装、三拓扑、Model 和维护消费者 | `release-consumers.log` |
| 并行变更后的 `run_tests.sh release`，选择 `package_install` 与 `component_packages` | 未进入 CTest：CMake 再生成在 `cmake/DcpInstall.cmake:64` 报“无法解析插件目录清单”；执行中测试输入也发生修改，不能称当前工作区整体通过 | `release-package-current.log`、`parallel-consumer-state.json` |
| `python3 -B scripts/ci/check-target-dependencies.py --build-dir build/release` | 补建当前缺失的 10 个测试目标后退出 0，实际对象、头依赖与独立链接守卫通过 | `guard-consumer-build.log`、`release-dependencies-final.log` |
| 退役专项入口的等价 suite/regex，使用 `run_tests.sh release --list` | 非空精确选择 55 项；仅验证选择，没有运行这 55 项测试 | `plugin-selection.log` |
| Python AST、Bash 语法、`git diff --check` | 通过；改动后再次复核 | `syntax.log`、`final-checks.log` |

```bash
CONAN_HOME="$PWD/.offline-env/conan-home-v2" \
DCP_CONAN_HOST_PROFILE="$PWD/.offline-env/conan-home-v2/profiles/dcp-offline" \
DCP_CONAN_BUILD_PROFILE="$PWD/.offline-env/conan-home-v2/profiles/dcp-offline" \
DCP_CONAN_LOCKFILE="$PWD/.offline-env/conan-home-v2/dcp-offline.lock" \
DCP_USE_OFFLINE_ENV=0 DCP_OFFLINE=1 DCP_BUILD_JOBS=4 ./scripts/build.sh release
```

未限定环境的 `./scripts/build.sh release` 首次被工作区已有 `.offline-env/bootstrap.sh` 与受控 SHA-256
不一致阻断；本轮没有覆盖用户改动或更新校验和来消除提示。改用官方支持的外部环境选项并复用现有
Conan home/profile/lock 完成离线构建。依赖守卫首次因当前测试对象未构建失败；补建 10 个明确缺失
目标后通过，不把缺对象的输出当通过。未运行 Debug、全仓测试、ARM、Sanitizer 或 systemd 容器；
真实包消费者仅使用测试临时安装根，没有部署宿主服务。本轮未提交或推送。
随后出现的并行 CMake 配置阻断位于本轮未编辑的 `cmake/DcpInstall.cmake`；本轮不覆盖、回退或
代替该项工作，当前整体包验证仍待其完成后重跑。前述 4/4 仅对应当时输入，不能覆盖后续格式 4 改动。

后续审查边界：`verify.sh` 公开路径迁移、开发启动 CLI 合并、测试入口实现语言统一需要同步消费者与
参数/失败合同；`legacy_registry_v7.py` 即使内联也必须保留旧格式规则，取消迁移能力需另行决定。
旧直接启停的 PID/回收回归须迁到正式 watchdog 行为后再删除，不能只删实现和测试。


## 2026-10-15：生产 SQLite CLI 交付补充

按生产数据库查询需求，将 Conan 受控 sqlite3 CLI 纳入 platform 清单：`tools/sqlite3` 为原生程序，
`bin/sqlite3` 入口只为当前 CLI 进程定位安装根 lib，复用唯一 `lib/libsqlite3.so`，保留参数、终端和退出码。
Release 移除 CLI 安装副本的非必需符号，Debug 保留；其余最小全量包边界不变。
证据位于 `build/verification/sqlite-cli/`，环境同下节。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `cmake -S . -B build/release`；同入口 `build/debug` | 两模式安装声明重新配置成功；`release-configure.log`、`debug-configure.log` |
| `./scripts/run_tests.sh release --regex '^dcp_scripts_(package_install\|component_packages)_test$' -- --parallel 1` | 2/2，81.53 秒；`release-tests.log` |
| `./scripts/run_tests.sh debug --regex '^dcp_scripts_component_packages_test$' -- --parallel 1` | 1/1，119.56 秒；`debug-tests.log` |
| 两模式安装后的 CLI 消费 | 清空预设 LD_LIBRARY_PATH 后，从包外目录使用 `-readonly` 读取实际 plugin.db，返回 Schema 8 与 dcp.acoustic；不存在的数据库返回非零且不创建文件；各构建树 `Testing/Temporary/LastTest.log` |
| `python3 build/verification/sqlite-cli/inspect_package.py` | 两模式 54 项唯一资产、12 个运行库；58 个普通文件无重复正文、SHA-256 匹配；`package-content.json` |
| `bash -n scripts/deploy/sqlite3`；`git diff --check` | 均退出 0 |

更新后 Release 归档为 12,137,091 字节，Debug 为 138,482,957 字节。实际包测试同时覆盖原安装、升级、
定向装卸及三拓扑计算；未扩大到全仓测试、aarch64 或 systemd 容器验收，未操作生产数据库或宿主服务。

## 2026-10-15：最小全量运行包

全量包改用格式 3：三个组件清单共用包根正文，运行库集中在 lib；安装事务保留共享文件归属，
继续读取格式 2 旧包。移除开发文档、示例、源码快照/补丁、旧库迁移资料、重复入口和元数据副本；
运行配置、Schema/catalog、看门狗及依赖许可保留。Release 只对安装副本移除非必需符号，Debug 保留调试信息。
本轮环境为 WSL Ubuntu 26.04、Linux x86_64，证据位于 `build/verification/minimal-package/`。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `DCP_BUILD_JOBS=4 ./scripts/build.sh release`；同入口 `debug` | 两模式生产构建退出 0；`release-build.log`、`debug-build.log` |
| `./scripts/run_tests.sh release --regex '^dcp_scripts_(package_install\|component_packages\|watchdog\|deployment_control\|build_delivery)_test$' -- --parallel 1` | 非空选择 5/5，151.36 秒；安装 41、看门狗 34、配置控制 14、构建交付 22 项内部用例及实际包消费通过；`release-tests.log` |
| `./scripts/run_tests.sh debug --regex '^dcp_scripts_component_packages_test$' -- --parallel 1` | 1/1，117.29 秒；`debug-tests.log` |
| 两模式实际包安装与消费 | 默认声学、Model 原包导入、三拓扑计算、端口冲突收尾、角色切换与恢复、升级保留、插件卸载/重装全部通过；各构建树 `Testing/Temporary/LastTest.log` |
| `python3 build/verification/minimal-package/inspect_package.py` | 两模式均为 52 项唯一资产、12 个运行库；全部 56 个普通文件无相同正文，归档 SHA-256 匹配；`package-content.json` |
| `git diff --check` | 退出 0；仅本次涉及的脚本、安装声明及当前文档发生修改 |

Release 归档为 12,005,446 字节（约 11.4 MiB），Debug 为 138,277,731 字节（保留调试信息）。
运行包不再依赖仓库示例；测试将消费者从源码复制到包外独立目录运行。新增回归覆盖格式 2 兼容、
共用库卸载保护、清单夹带/遗漏/重复/路径拒绝，以及共享正文或权限冲突时保留原归档并清理临时目录。
本轮未执行全仓测试、aarch64 实机或 systemd 容器验收；未操作宿主服务或生产安装根，未执行发布。
范围外 P2：现有 brpc Conan recipe 和构建包没有交付 licenses 目录，原运行包也缺少对应许可文件。
建议单独补齐 recipe 的许可安装并刷新受控离线清单；本轮未扩大到依赖 recipe 和离线归档变更。

## 2026-10-15：隔离工作树代码质量优化

基线为 `fce44aa5`；修改位于 `build/quality-evidence-20261015` 的
`codex/quality-evidence-20261015` 分支。原检出 `v2.0.0` 及三个未跟踪离线缓存包保持原样。
按架构和实际调用链审查后保留以下三项；没有修改接口签名、线上协议、持久化结构或数值算法，
没有新增抽象、状态、依赖或间接调用。实施与验证阶段未提交、合并、推送、部署或发布；
提交阶段按用户追加授权创建本地提交，不合并、推送、部署或发布。

| 优先级与问题证据 | Before → After | 修改文件与行为验证 |
|---|---|---|
| P2：租约过期但未清扫时，旧 UUID 重登记绕过在线冲突；新增回归在旧实现中 2 项失败，目录在线数由 1 错增至 2 | 过期记录直接续租 → 重新核对在线发布与端点，无冲突才原地续租并保留在途计数 | `src/platform/execution/PluginCatalog.cpp`、`test/platform/execution/unit/PluginCatalogTest.cpp`、`src/platform/README.md`；覆盖版本别名、摘要、操作定义、端点冲突及无冲突恢复 |
| P2：Conan 把编译器设为普通变量，缓存缺 `CMAKE_CXX_COMPILER`，正式 tidy 入口实际退出 2 | 只读缓存字段 → 缺失时精确读取当前 CMake 版本的编译器元数据；缺失或损坏仍失败 | `scripts/verify.py`、`test/scripts/test_verify.py`；15/15，含旧版本残留、缺文件和错误声明；真实 GCC 15/LLVM 18 入口恢复 |
| P3：文件长度损坏不设置 errno，提交诊断实际为“失败: Success” | 系统调用和属性校验合并 → 分别报告属性、长度、类型及同步失败；错误码及回滚保持 | `src/infra/storage/FileStore.cpp`、`test/infra/payload/unit/PayloadTest.cpp`；截短原文件及替换临时名称均先复现，再验证具体诊断、不可读取及文件/容量释放 |

环境为 WSL Ubuntu 26.04、Linux/x86_64、GCC 15.2、CMake 4.2.3、C++17、LLVM 18。
独立配置复用原检出的 Conan toolchain 和只读依赖缓存，构建产物写入隔离树；
使用已配置环境的底层 CMake 执行生产构建，测试使用正式入口。
以下命令均在隔离工作树根目录运行，证据位于该树 `build/verification/quality-evidence/`。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_TOOLCHAIN_FILE=/home/ss/workspace/dcp/build/debug/conan_toolchain.cmake` | 配置成功，独立编译数据库及当前编译器元数据有效 |
| `cmake --build build/debug --parallel 4` | 完整生产构建及修改后的最终重新链接均退出 0；`debug-build.log`、`final-production-build.log` |
| `python3 test/scripts/test_verify.py` | 15/15，无跳过；`01-tests.log` |
| `./scripts/run_tests.sh debug --suite infra --regex '^dcp_infra_payload_test$' -- --parallel 1` | 1/1；`02-after.log`；旧实现的两个损坏场景见 `02-before.log` |
| `./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_execution_plugin_release_catalog_test$' -- --parallel 1` | 最终 1/1；`03-final-test.log`；旧实现 3 个新增测试中 2 个失败，见 `03-before.log` |
| 下列消费者命令，构建并行度为 4 | 16/16，4.39 秒，含目录/服务、节点目录、JobRegistry、结果流和 TaskStream；`final-consumer-tests.log` |
| `./scripts/verify.sh format`，显式选择两实现与两个测试文件 | 4/4；`git diff --check` 通过 |
| `./scripts/verify.sh tidy --mode debug`，分别选择 `FileStore.cpp`、`PluginCatalog.cpp`、`PluginCatalogTest.cpp` | 全文件检查均退出 0；提示级诊断保留；`02-production-tidy.log`、`03-tidy.log`、`03-final-test-tidy.log` |
| `python3 build/verification/quality-evidence/CheckPayloadStatic.py` | 原基线 `PayloadTest.cpp` 全文件有 8 条阻断，当前全文件仍有同类 8 条；新增测试区域及生产实现均退出 0；准确命令、退出码和基线诊断见 `02-static-results.json` |

```bash
CMAKE_BUILD_PARALLEL_LEVEL=4 ./scripts/run_tests.sh debug \
  --suite infra --suite platform --suite transport \
  --regex '(infra_|plugin_release_catalog|plugin_directory|plugin_service|job_registry|node_directory|plugin_invocation_rpc|outcome_flow|task_stream)' \
  -- --parallel 1
```

最初单独启动载荷测试时使用了错误的二进制目录，退出 127；改用 CTest 登记的
`build/debug/test/infra/dcp_infra_payload_test` 后才取得旧实现失败证据。
目录新增测试的第一轮 tidy 有 7 条 optional 阻断，补齐显式失败分支后，最终全文件检查退出 0。
这些中间失败不作为通过证据。载荷测试的原有移动后对象与 optional 诊断没有扩大修改；
其全文件 tidy 仍不通过，不能称全仓或全部测试源码静态检查通过。
本轮未运行 Release、全仓测试、Sanitizer、aarch64 或多机器实网；系统调用失败未新增逐项故障注入。

剩余候选与审批边界：

- P2：`JobRegistry::CompleteTask` 领取完成权后，可能仍持有带 `kMayContinue` 的失败报告；
  `JobTable::Sweep` 只从 Running 推导继续执行风险，Publishing 超时可能记录 false，最终用于 HTTP
  `execution_may_continue`。先人工确认“一律保守为 true”或“保存原完成报告事实”的语义，
  再补发布/超时竞争及 HTTP 消费者验证；本轮没有改变该对外状态政策。
- P3，待核对：架构文档称 Model 有“加载前后变化复核”，当前摘要计算内部检查文件变化，
  `ModelMain → ModelLibrary::Load` 未体现加载前后重算摘要。模块要求包运行时只读；
  应先澄清该句的范围，再决定校正文档或单独批准包变更防护，不据此直接增加加载机制。
- P3：载荷测试全文件的 8 条既有 tidy 阻断建议另行核对，区分有意验证移动后对象与真正缺少检查的访问。

## 2026-10-15：1.6.1 全量交付与单看门狗

生产源码与公开 CLI 已实现完整包、首次 combined/acoustic_node01、Model 宿主待导入、单个 root
dcp-watchdog.service 和显式 manual。管理操作通过受保护本机 socket；角色仍以 YAML 为准，
组件文件以清单为准，启用/卸载意图独立保存，运行与重启额度来自看门狗真实子进程。
完整行为和边界见 [实施记录](full-bundle-watchdog-implementation.md)。

验证环境为 WSL Ubuntu 26.04、Linux x86_64、GCC 15.2、CMake 4.2.3、Conan 2.29.1、Python 3.14。
证据位于 `build/verification/full-bundle-watchdog/`。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release`，各限制四核 | 正式程序两配置退出 0，配置生成与原生消费者编译完成 | `debug-build-final.log`、`release-build-final.log` |
| `./scripts/run_tests.sh debug -- --parallel 1` | 完整 113 项，112 通过；Model 调用超时/实际槽位时序用例失败一次，以下定向复验通过；不称此轮 113/113 | `debug-tests-complete.log` |
| `./scripts/run_tests.sh debug --regex '^dcp_model_process_test$' -- --parallel 1` | 1/1，4.01 秒，目标内 14 个真实 Model 进程用例通过 | `debug-model-process-recheck.log` |
| `./scripts/run_tests.sh release -- --parallel 1` | 完整 113/113，332.26 秒 | `release-tests-complete.log` |
| `python3 test/scripts/test_package_install.py` | 36 项通过；摘要、架构、路径、共享资产、批量事务与卸载回滚、完整来源匹配、升级保留选择 | `package-contract-final.log` |
| `python3 test/scripts/test_watchdog.py` | 34 项通过；真实仿真子进程/READY/IPC/回收，额度耗尽锁存、窗口流逝不解锁、长 import 继续监督、并发恢复与退避 | `watchdog-contract-final.log` |
| `python3 test/scripts/test_deployment_control.py` | 14 项通过；停止失败不改配置、角色失败回滚、启用意图与临时运行、离线遗留核验、事务线程和 IPC 参数 | `deployment-contract-final.log` |
| 两配置 CTest 的 `dcp_scripts_component_packages_test` | 均通过；一次全量包真实安装、默认声学与端口冲突收尾、角色启动失败恢复、原 Model 包导入/计算、三拓扑及双执行节点、在线装卸和精确来源重装、保留配置地址迁移、升级保留模式/禁用/卸载 | 上述两配置完整日志 |
| `python3 test/scripts/test_watchdog_systemd.py --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz --evidence-dir build/verification/full-bundle-watchdog/systemd-release-recheck` | 独占 Ubuntu 26.04 systemd 容器通过：唯一服务/root/notify/开机启用、实际 BTL1、两次 3 秒重启、第三次拒绝、显式恢复、整 cgroup 停止、systemd→manual 和升级保留模式 | `systemd-release-recheck/report.json`、`journal.log`、`container.json` |
| 两配置 `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 生产禁链、实际头依赖、独立测试链接与动态库检查通过 | `debug-dependencies.log`、`release-dependencies.log` |
| LLVM 18 格式、Python AST、Bash 语法及 `git diff --check` | 20 个手写 C++、12 个 Python、4 个 Bash 通过；后续六个 Python 修改又完成 AST 复核 | `final-format.log`、`final-script-syntax.log` |
| `./scripts/verify.sh tidy --mode debug`，限定 9 个修改的生产编译单元 | 前置检查退出 2：当前 CMakeCache 没有旧入口要求的 CXX 编译器字段；使用真实 CMake 编译器元数据并逐项核对编译数据库的等效 LLVM 18 检查，9/9 退出 0，19 条提示、0 error | `final-tidy.log`、`final-tidy-metadata.log` |

真实 systemd 259 保留异常退出的 `Result=signal`；额度验收结合 failed/MainPID=0/NRestarts=3 和
journal 的 `Start request repeated too quickly`，不只假定 Result 必须为 start-limit-hit。
早期服务模板 WorkingDirectory 引号、维护回滚未等待退避和旧单元断言失败均已修正，旧日志保留。
消费副本迁移至构建文件系统以避免 /tmp tmpfs 容量不足；三个本轮失败现场保存配置/清单/日志后，
核验无活跃受管代次再回收，其他临时目录和用户缓存保持。

随包文档冻结后再次组包并执行最终安装消费，最终摘要及复验结果写入上述实施记录和证据目录。
本轮未覆盖 aarch64 实机、跨机器实网、其他系统/Python 组合、全仓 tidy 或新 Sanitizer；未部署用户现有环境。

## 2026-10-14：可入库的完整离线依赖闭包

分发沿现有 `.offline-env` 增量补齐，保持根 `conanfile.py` 的现行版本：16 个库/测试
recipe/source 归档共 71,248,029 字节，受控分发（含 wheels、recipe 镜像及入口）
共 78,227,867 字节。归档由 Conan 2.29.1 原生生成，包含完整源码与精确 recipe revision，
不含 binary package；brpc/protobuf 更新到现行版本，并补齐 Abseil、Eigen、ms-gsl、stduuid。

正式构建自动恢复，优先系统 Conan，系统 CMake 通过真实版本的 platform tool 提供。
Manifest 生成的锁文件固定 host/build/test revision；本次本地 recipe 导出必须匹配分发。
缺失、空或 dirty 源码可以恢复，已有 binary/default profile 与原缓存保留；分发生成器只
复用 SHA 与 revision 均匹配的归档，缺源码或生成失败不发布部分资产。

证据位于 `build/verification/offline-dependencies/`。验证副本先创建候选 Git 快照，
仅复制其 `.git/` 到空目录后执行 `git reset --hard HEAD`，未复制用户历史 Conan cache、
构建产物或 Global。全部实际依赖解析及编译通过 `unshare -Urn` 独立网络命名空间执行，
构建并行数为 4。环境为 Linux x86_64、GCC 15.2、Python 3.14、CMake 4.2.3、Conan 2.29.1。

| 实际命令/范围 | 结果 | 证据 |
|---|---|---|
| `.offline-env/verify.sh` | 16 个原生归档、实际源码、revision、禁止 binary 和完整 SHA 覆盖通过 | 分发清单及 `SHA256SUMS` |
| 仅候选 `.git/` 恢复最终 683 个文件 | 成功；入口与归档正文均为普通 Git 文件 | `git-copy.json` |
| `unshare -Urn bash .offline-env/verify-closure.sh` | 空缓存 Debug/Release 图均与 16 个精确 revision 一致 | `closure-final.log`、`closure-final-result.json` |
| `DCP_BUILD_JOBS=4 unshare -Urn bash scripts/build.sh release` | 从空缓存编译全部依赖及三个正式程序成功，540.68 秒 | `release.log`、`release-result.json` |
| 同入口 `debug` | Debug 依赖源码与三个正式程序成功，506.79 秒；仅复用通用头库与工具 | `debug.log`、`debug-result.json` |
| 最终入口两配置复验 | 本地 export JSON、revision 锁及缓存复用通过，Ninja 无待编译目标 | `release-final.log`、`debug-final.log` |
| `unshare -Urn bash scripts/run_tests.sh release --suite scripts --regex '(offline\|build_delivery\|prepare_offline_bundle)' -- --parallel 1` | CTest 4/4；内部 60 项全部通过，无跳过 | `tests.log`、候选 `LastTest.log` |
| 真实隔离分发生成器及第二次刷新 | 当前 16 包全部通过，第二次 SHA 不变 | `real-generator.stdout` |
| 修改 Bash 入口 `bash -n`、本轮文件 `git diff --check` | 通过 | 最终工作区限定检查 |

验收期间出现并行的版本、启动与部署修改；一次同步误带其声明而未带新源码，导致候选配置
失败。随后仅在自建验证副本恢复任务开始时的业务基线 `24e8027f`，叠加本轮离线文件，
最终两配置与相关测试均通过。主工作区并行改动及三个原有未跟踪压缩包保持原样；不能据此
宣称并行工作区全量通过。未覆盖 aarch64 实机、其他 GCC/CMake/Python 版本组合、全量
业务测试、Sanitizer、部署或发布。提交前新增归档仍属于工作区，复制主仓 `.git/` 需先提交。

## 2026-10-14：calculate 单个同步 HTTP 接口

所有公开计算统一为 `POST /api/dcp/v4/plugins/{plugin_id}/calculate`，同次响应直接交付原业务正文。
目录 GET/HEAD 及详情完整定义保留，旧 Job 和内部操作名 HTTP 路径退役。请求与成功响应均不增加业务参数头，
成功使用标准 Content-Type/Content-Length；内部 Job、请求和实际回执仅参与调度、日志或错误正文诊断。
完整结果在共享预算内读取，IOBuf 保活正文、FileLease 和 Admission 到 socket 队列最后引用释放。
平台为 WSL Linux/x86_64、GCC15、C++17、brpc1.18；现有 protobuf/Abseil 并行改动原样保留。

证据目录为 `build/verification/http-synchronous/`，当前源码摘要为 `final-source-state.json`。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 正式程序两模式退出 0；最后截止复核后 Debug 再次退出 0 | `final-debug-build.log`、`final-debug-rebuild.log`、`release-build.log` |
| `./scripts/run_tests.sh debug --suite platform --suite model --suite fast_acoustic --regex '(api_\|job_(registry\|values)\|node_directory\|application(_combined_lifecycle\|_end_to_end)?_test\|execution_(outcome_flow\|lifecycle)\|model_process\|fast_acoustic_http\|m1_\|nested_\|cancellation_)' -- --parallel 2` | 29 项初轮 20 通过；下述 9 项断言修正后定向 9/9，最终全部涉及范围通过 | `calculate-final-tests.log`、`m1-final-recheck.log` |
| `ctest --test-dir build/debug --output-on-failure --parallel 2 -R '^dcp_platform_(m1\|nested\|cancellation)_(cross_plugin\|remote\|combined_remote)_test$'` | 9/9，4.76 秒；未启用公开 calculate 正式映射 503，未执行内部根任务 | `m1-final-recheck.log` |
| `./scripts/run_tests.sh debug --suite http-e2e --suite scripts --regex '(e2e\|component_packages\|build_delivery\|target_dependencies)' -- --parallel 1` | 5/5，204.42 秒；安装独立普通消费者、Model 两 ABI、两节点分别真实执行、声学三拓扑及实际依赖门禁 | `delivery-tests.log` |
| `./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_api_(server\|service)_test$' -- --parallel 1` | 最后准备截止复核后的 2/2，6.12 秒；server 33 个行为用例 | `final-api-recheck.log` |
| `./scripts/run_tests.sh release --suite platform --suite model --suite fast_acoustic --regex '^dcp_(platform_(api_(server\|service\|route)\|job_registry\|node_directory\|m1_same_instance)_test\|model_process_test\|fast_acoustic_http_(combined\|control_execution\|multi_node)_test)$' -- --parallel 2` | 10/10，21.94 秒 | `release-tests.log` |
| `python3 test/FastAcoustic/system/test_http_consumer_contract.py --consumer examples/FastAcoustic/HttpClientMain.py` | 36 场景通过；同脚本在正式 CTest 和安装副本消费者中再次通过 | 消费者合同及上述安装日志 |
| `bash build/verification/http-synchronous/RunAsan.sh` | 独立配置、专项目标构建、API server/service 与 JobRegistry 3/3，7.20 秒；泄漏检查和错误即停，仅使用既有 BrpcLeak.supp | `asan-config.log`、`asan-build.log`、`asan-tests.log` |
| `python3 build/verification/http-synchronous/FinalQa.py` | 28 个改动 C++ 格式、5 个 Python AST 与 git diff --check 通过 | `final-source-state.json` |
| `./scripts/verify.sh tidy --mode debug src/platform/api/HttpServer.cpp src/platform/api/HttpGateway.cpp src/platform/job/JobRegistry.cpp src/platform/job/JobTable.cpp src/platform/node/NodeDirectory.cpp` | 退出 0，无阻断；保留函数大小、既有 move/成员初始化等提示，不称零告警 | `final-tidy.log` |

本次最初保留 202 回执头的中间实现已按用户后续要求移除，不作为最终合同。普通 brpc HTTP 的标准定长响应
需要完整正文准备，旧 ProgressiveAttachment 及其独立绝对发送期限退出；读取准备期限保留 120 秒，
网络发送由 brpc 管理。背压未退出时 Stop/Join 保留文件、正文和预算直到真实队列释放；断连回收及停止保活已覆盖。
首轮旧路由、元数据基线和 M1 错误分类断言失败均保留原日志，不能把它们当作通过。
上述验收不包含全仓全量、ARM、TSan、多机器实网或 Conan 依赖内部插桩；未修改 Global，验收阶段未提交、部署或发布。

## 2026-10-14：protobuf 6.33.5 与 Abseil 静态链接

DCP 与本地 brpc 1.18.0 recipe 统一使用 protobuf 6.33.5；Abseil 作为传递依赖固定为
20260107.1，采用 `shared=False/fPIC=True`，其余已有库保持共享。brpc 固定共享包类型，
显式开启 `BUILD_SHARED_LIBS=ON` 并检查共享产物；其对象目标通过已有 common_config 消费
protobuf 的公共使用要求。DCP 仍沿协议目标传递必要头与链接要求，不给值目标追加依赖。
protoc 绑定当前 Conan protobuf 包，避免旧 CMakeCache 的 3.21 生成器与新运行库混用。

初验工件原位于 `build/verification/protobuf-6335/`；平台为 Linux/x86_64、GCC 15、C++17。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug`；`./scripts/build.sh release`，以 taskset 限制每配置 3 核 | 两配置退出 0；三个正式程序使用新生成代码和共享 brpc | `debug-build-final.log`、`release-build-final.log` |
| `CONAN_HOME=/home/ss/workspace/dcp/.offline-env/conan-home ./.offline-env/bin/conan graph info . -pr=default -pr=conan/profiles/amd64 -s=build_type=MODE --no-remote -f=json`，MODE 为 Debug/Release | 两配置图解析成功，包均命中缓存；protobuf 共享、Abseil 静态 PIC；15 个非测试库包 | `debug-graph-final.json`、`release-graph-final.json` |
| `./scripts/run_tests.sh debug -- --parallel 3`；同命令改为 release，以 taskset 限制每配置 3 核 | 初轮 101/107、103/107；并行业务/测试更新后复验 103/107、102/107；均不是全量通过 | `debug-tests-final.log`、`release-tests-final.log`、`debug-tests-recheck.log`、`release-tests-recheck.log` |
| `./scripts/run_tests.sh release --suite platform --regex dcp_platform_api_service_test -- --parallel 1 --repeat until-fail:3` | 第一次即失败，未执行三次；目标 0/1、内部用例 12/15，当时下载响应头与新断言不符 | `release-api-recheck.log` |
| `./scripts/run_tests.sh release --suite scripts --regex dcp_scripts_component_packages_test -- --parallel 1`，文档稳定后复验 | 目标 0/1；组合安装不再出现文档冲突，已安装程序的 E2E 在读取 Content-Length 时失败 | `release-components-recheck.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`；同命令改为 build/release | 两配置生产禁链、源码、实际头依赖、独立测试链接及动态库检查通过 | 当前两配置构建图 |
| `cmake --install build/release --prefix build/verification/protobuf-6335/install/release/COMPONENT --component COMPONENT`，三个组件分别安装 | 均退出 0；各组件含 Abseil LICENSE 和完整运行库闭包 | `install-platform.log`、`install-acoustic.log`、`install-model.log` |
| `python3 build/verification/protobuf-6335/VerifyRuntime.py debug`；同命令改为 release | 同包 protoc 均为 33.5；Abseil 包含 91 个静态归档、无共享库；两配置三个程序及 Release 三安装组件闭包均解析成功 | `debug-runtime.json`、`release-runtime.json` |
| 修改的 Conan Python 文件 AST 检查；`git diff --check` 限定本轮六文件 | 通过；不覆盖并行业务改动 | 当前补丁 |

Abseil 对象实际进入 protobuf、brpc 和程序；这减少独立 `.so` 部署项，不等于移除编译依赖或
只嵌入一份实现。两个模式的运行闭包均无 `libabsl*.so` 和旧 protobuf 运行库；
protobuf 6 额外需要同包 `libutf8_validity.so.33.5.0`，三个安装组件均已收集。
brpc 重复 shared 选项告警与 protobuf 3.x 生命周期告警已消除；OpenSSL、SQLite、ms-gsl
旧 recipes 的 Conan 接口弃用告警仍保留，未在本轮扩大版本升级或关闭告警。

首轮依赖编译缺少 Abseil 头，通过 brpc 对象目标的 protobuf 目标传播修复；旧 protoc 缓存导致
生成代码编译失败，通过同包工具绑定修复。移除 brpc 重复 shared 选项的中间版本遗漏共享开关，
只产出静态库；显式开启并增加产物检查后重新构建两配置，最终记录确认 `libbrpc.so`。
中间失败/诊断日志保留，不作为最终配置通过证据。

测试期间工作区存在并行 HTTP/任务树整改。首轮 HTTP 路径与嵌套错误码断言已在该整改中更新，
另有一次既有停止超时；后轮剩余三个声学 HTTP 拓扑失败为成功响应 chunked 与唯一
Content-Length 断言不一致，Debug 组件包消费者同样拒绝该响应。此分帧路径由现有
ProgressiveAttachment 决定，不涉及 protobuf/Abseil 生成类型，本轮未修改 HTTP 实现或断言。
Release 另有一次 RPC 端口监听冲突，以及打包时本轮更新 reference.md 导致三个组件共享文档
内容不一致而拒绝组合安装；这些失败均如实保留，不能据局部通过宣称全量测试通过。

固定本轮文档后定向复验组件包，共享资产冲突不再出现；随后已安装程序 E2E 因成功响应没有
Content-Length 而失败。API 服务串行复验没有重现端口冲突，但三个新用例仍要求固定长度、
无 Transfer-Encoding 和 DCP 扩展头，与当时下载实现不一致。以上为当时记录的范围外 P2：HTTP
整改在当时的实现与消费者合同尚未同步，阻断了该次全量验收；该整改的后续验收见上节。
本轮保留其业务及测试改动，不修改这些断言，也不据隔离结果宣称端口或停止偶发问题已修复。

当前新依赖的 recipes、源码及两配置二进制已进入活动 Conan 缓存；未重制旧 `.offline-env`
分发包，其 sources 目录缺失及 brpc 1.17.0 旧导出脚本是既有问题。未覆盖 ARM、Sanitizer、
任意外部 Model 自带的其他 protobuf/Abseil 或跨版本动态库符号绑定；验收阶段未提交、部署或发布。

提交阶段依用户授权补交本轮依赖升级；此前日志精简已独立提交。补交前再次尝试两配置
`./scripts/run_tests.sh MODE -- --parallel 3`，均退出 1；复验期间原构建目录及上述证据日志
消失，随后出现新的 Release 构建树，清理来源未确认，未取得完整测试计数，不作为通过证据。
以上历史命令、计数保留自当时实际结果，日志工件已不在本地。补交时 Conan Python AST 和
六文件差异检查通过；本次仍不宣称工作区全量测试通过，不部署或发布。

## 2026-10-14：公共 Proto 六文件收敛与查询/登记整改

公共协议按功能收敛为六个无版本后缀的文件和 `dcp_protocol_<文件主名>` 目标；内部三个 Proto 的文件名与
package 保持不变。关联 ID 在调用和取消边界使用同一值规则，查询错误独立于正常缺失，正式消费者不从
错误建立未启动、结果确认或真实退出事实。登记直接复用实例广告，服务端额外核对端点允许策略。
package/RPC 保持 v10，旧登记线格式不兼容，Platform 和插件须同批升级，不提供转换层或旧目标别名。
按用户追加要求移除所有未使用的 `reserved`；`src/test` 全部 11 个 Proto 均无此声明，现有编号不重排。

声学失败来自原核并行原子累加 float 声压的顺序差异，未发现插件转换或序列化损坏。回归对齐已有核心
测试的数值合同：BTL1 头部与单线程正文仍逐字节一致，并行固定夹具按 1e-3 dB 容差逐值比较；
Coherent/Incoherent/SemiCoherent、1/2 线程各重复五次复用常驻池，检查长度、头部、有限数值及资源排空。
本轮未修改求解器、固定原核快照或受控补丁，不宣称并行输出逐字节确定。

以下证据位于 `build/verification/proto-consolidation-20261014/`，均基于本轮重新配置、编译的生成目标。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug`；`./scripts/build.sh release` | 两配置退出 0；六个公共生成目标和正式消费者通过；最后协议分组调整后再次构建通过 | `debug-build-final.log`、`release-build-final.log`、`debug-build-layout.log`、`release-build-layout.log` |
| 下列六套件命令，MODE 分别为 debug/release | 各 86/86，41.27 / 40.23 秒，退出 0 | `debug-tests-quiet.log`、`release-tests-quiet.log` |
| `python3 test/scripts/test_target_dependencies.py` | 32/32，通过六文件清单及禁链回归 | `target-dependency-tests.log` |
| `python3 test/scripts/test_run_tests_suites.py --source-dir . --build-dir build/debug` | 11/11，通过非空套件选择和公共目标识别 | `suite-script-tests.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`；同命令改为 build/release | 两配置实际生产图、头依赖和值目标禁链通过 | `debug-dependencies.log`、`release-dependencies.log` |
| `./scripts/verify.sh format`，显式选择本轮 49 个 C++ 文件；另检查 FastAcousticPluginTest.cpp | 合计 50 个手写文件通过，LLVM 18 | `changed-cpp.txt`、`format.log`、`format-acoustic.log` |
| `./scripts/verify.sh tidy --mode debug`，显式选择受影响实现及头消费者 | 18 个编译单元无阻断；有提示级诊断，不是零告警 | `tidy.log`、`tidy-consumers.log` |
| `git diff --check`；源码/测试/构建旧公共引用与全部 Proto reserved 扫描 | 空白检查通过，无旧公共引用或 reserved 声明 | 当前补丁及 `source-checks.log` |

```bash
./scripts/run_tests.sh MODE --suite contracts --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3
```

初轮 Debug 82/86 中的新增测试清理与端点策略夹具已修正；专项复验 3/4 后只剩声学并行字节比较失败。
Release 初轮 85/86 为同一声学失败。修正声学比较合同后，中间 Debug 批量 85/86、Release 84/86
分别出现生命周期/实例停止超时，保留 `debug-tests-final.log`、`release-tests-final.log`；
失败目标隔离复验均连续三次通过，日志为 `debug-lifecycle-recheck.log`、`release-lifecycle-recheck.log`。
随后完整六套件两配置均通过。既有配置精简验证已记录同类实例停止超时；本轮未改停止机制或其断言，
隔离与最终批量通过不能证明 P2 偶发问题已修复，具体确认尾部仍待单独定位。

原计划套件脚本命令缺少必填 `--source-dir`，首次退出 2；上表为补齐参数后的实际成功命令。
首次生产编译曾把查询错误处理误放在结果报告入口，编译阻断后已修正，原日志保留。
验证范围为 Linux/x86_64 Debug/Release 和上述非空套件，未覆盖 ARM、Sanitizer 或其余套件。
工作区基线三个未跟踪离线缓存包原样保留；实施与验证阶段未提交、部署或发布。
提交阶段依用户追加授权，仅提交本轮协议整改、声学回归与配套文档；不部署或发布。

收口时仅将 task_execution.proto 的顶层枚举移到消息与服务之间，两配置重新生成并构建。
分组调整前后的 task_execution.pb.h/.cc SHA-256 完全相同，证据为 proto-layout-check.log；
未重复扩大行为测试，以上六套件结果仍覆盖相同生成代码与实现。

## 2026-10-14：Platform 角色组合与共享 RPC

PlatformGeneration 不再用两个可空能力成员隐式表达角色组合。variant 只持有一个完整的
control、execution 或 combined 角色；combined 在同一所有者中组合执行、控制和共享 RPC。
三个 StartRole/DrainRole 分别完整表达角色顺序，原启动故障边界、停止期限及失败保活仍然适用。
SharedTaskServices 改为组合两个单继承协议适配器，来源判断及服务描述符保持原合同；
完整角色进入整代所有权后才注册 RPC，部分注册失败仍保留全部借用。未新增依赖或运行时多态层。

本次复用既有行为回归：三角色逐阶段启动失败、部分构造失败、真实执行和代理尾部未排空、
同端口重启、并发停止，以及四拓扑的工作流、嵌套和取消。未添加仅检查实现结构的测试。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug` | 退出 0，正式程序及当前 PlatformGeneration 编译通过 | `build/verification/platform-role-build.log` |
| `./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_(application(_combined_lifecycle\|_end_to_end)?\|execution_lifecycle\|(m1\|nested\|cancellation)_(same_instance\|cross_plugin\|remote\|combined_remote))_test$' -- --parallel 1` | 16/16，19.02 秒 | `build/verification/platform-role-tests.log` |
| `cmake --build build/asan --parallel 3 --target dcp_platform_application_test dcp_platform_application_combined_lifecycle_test dcp_platform_execution_lifecycle_test` | 退出 0，三个生命周期消费者重编通过 | `build/verification/platform-role-asan-build.log` |
| 下列 ASan/UBSan 复验命令 | 3/3，共 31 个用例，9.33 秒 | `build/verification/platform-role-asan-final-tests.log` |
| `./scripts/verify.sh format src/platform/application/PlatformGeneration.cpp src/platform/application/PlatformGeneration.h` | 通过，LLVM 18 | 当前所选文件 |
| `./scripts/verify.sh tidy --mode debug src/platform/application/PlatformGeneration.cpp` | 无阻断，保留既有成员 const 命名及冗余初始化提示；新实现无诊断 | `build/verification/platform-role-tidy.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`；`git diff --check` | 目标依赖门禁及空白检查通过 | 当前 Debug 构建及补丁 |

后续为 PlatformGeneration.h/.cpp 补充职责、RPC 来源、借用关系及收尾状态注释。
与补注释前快照逐项比较，两文件代码标记完全一致；再次通过 LLVM 18 格式及 `git diff --check`，未重跑行为测试。

```bash
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/asan --verbose --parallel 1 \
  -R '^dcp_platform_(application(_combined_lifecycle)?|execution_lifecycle)_test$'
```

首轮 Sanitizer 未设置仓库既有的 `BrpcLeak.supp`，三个目标均仅因 brpc 的保留池泄漏报告失败，
失败输出保留于 `build/verification/platform-role-asan-tests.log`。按既有配置复验后，实际抑制匹配为
application 85 项 / 7480 字节、execution lifecycle 54 项 / 4752 字节、combined lifecycle 12 项 / 1056 字节，
均为 `brpc::Server::StartInternal`；没有新增抑制或关闭 DCP 泄漏检查。

当前证据仅覆盖 Linux/x86_64 Debug、上述集成/系统范围及三个 ASan/UBSan 生命周期消费者。
未运行全量测试、Release、ARM 或 TSan，Conan 共享依赖未重新插桩。原有 HTTP 和离线缓存改动保留；
验证阶段未提交、部署或发布；提交阶段依用户追加授权，仅提交角色组合、注释和相应文档，不部署或发布。

## 2026-10-14：运行配置精简

配置文件只保存确需用户选择或随部署环境变化的参数；心跳、期限、扫描、诊断、
RPC 线程和各类内部容量由所属代码维护。规范与运行字段见 README 和 reference.md。
YamlReader 仅提供基础读取与类型转换，不维护配置键白名单；不再读取的键自然忽略，模板删除旧策略项。
Model 包的身份、ABI、操作及容量仍属于外部发布合同，构建与服务环境参数保留。

Platform 移除无消费者的 node_name，默认派发窗口统一为原正式模板及 JobExecutor 的 4。
Model 不暴露 ABI 未消费的线程选项；FastAcoustic 在具体入口读取线程和快照配置，
保留一次读取结果，同步宿主线程预算，并按值交给执行器装配，不丢弃结果或在加载时重读文件。
公共插件日志等级和终端输出实际进入初始化，滚动策略固定为 50 MiB / 5 份归档。
节点租约复核实际本机心跳间隔，节点扫描间隔拒绝非正数与换算范围溢出。

测试构建专用的 dcp_platform_timing_fixture 使用正式 PlatformApp，在代码中设置秒级测试期限。
三拓扑测试使用 --check-timing 继续验证 timed_out、410 和真实求解池恢复；安装包消费者使用
实际 dcp_platform，验证一小时结果保留及超过旧短保留期后仍可下载。测试宿主不安装到生产组件。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| ./scripts/build.sh debug | 最终退出 0，三个正式进程构建通过 | build/verification/config-simplification/debug-build-final.log |
| ./scripts/run_tests.sh debug --suite infra --suite platform --suite plugin_framework --suite model --suite fast_acoustic --suite scripts -- --parallel 2 | 最终 101/102；配置、声学装配、三拓扑计时及实际安装包通过；实例隔离目标停止超时一次 | debug-tests-final.log |
| ./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_execution_instance_test$' -- --parallel 1 --repeat until-fail:3 | 同一目标隔离运行连续 3 次通过，未修改停止实现或放宽断言 | instance-repeat.log |
| python3 scripts/ci/check-target-dependencies.py --build-dir build/debug | 退出 0，生产禁链、源码、实际头依赖和测试链接通过 | 当前 Debug 构建 |
| LLVM 18 检查全部改动的手写 C++ 及新增测试宿主；改动 Python AST 检查；git diff --check | 均通过 | 当前源码 |

以上日志均在 build/verification/config-simplification/。首轮 100/102 的失败来自旧配置拒绝期望与
生产安装包仍等待秒级超时/过期，已按当前配置边界及两类测试策略修正，记录保留在 debug-tests.log。
最终唯一批量失败是 ReusedWorkerAndPluginPortsCannotExecuteStaleTargets 的插件停止尾部未在既有 5 秒内排空。
该测试直接构造内部 Options，不加载 YAML；相关运行默认值、测试及宿主停止实现未修改。
隔离复验不能证明偶发问题已修复，具体等待阶段尚未定位；范围外 P2 问题影响端口复用场景的停止稳定性，
建议另行诊断端点复用后的停止尾部。

本轮只覆盖上述 x86_64 Debug 范围，未运行 Release、ARM 或 Sanitizer；验证阶段未提交、部署或发布，
已有离线源码压缩包保持不变。
收口时 PlatformGeneration.cpp 出现新的并行编辑，已原样保留；上表测试基于此前版本，不覆盖该编辑。
最终格式检查与 source-state.json 摘要仅包含本轮拥有的改动文件，排除这处并行编辑。
提交阶段依用户追加授权，仅提交本轮配置精简及配套文档、消费者和测试；并行编辑与离线缓存留在工作区。

## 2026-10-14：HTTP v4 普通服务注册与渐进接收

本轮按用户确认恢复渐进接收：同一个独立 brpc 1.18.0 HTTP Server 普通注册 `api/status` 两个
`default_method`，DCP 按原始路径及方法分派。HTTP v4 URL、字段、Content-Type 和原始业务正文不变；
不修改 brpc、不增加代理、Base64、业务正文 DOM 或重新序列化。现行设计见 API README 与架构文档。
原先完整缓冲及 REST 候选的记录保留为历史证据，不能作为本轮实现的完成证明。

接收许可在请求头阶段取得，已知长度预留声明值，chunked 按实际字节增长；仅完整成功才调用 Gateway。
默认接收绝对期限恢复为 60000 毫秒，调用期限仍从完整正文交付业务起算。读取器只记录状态和原字节，
入口回调在 bthread 中等待，并在安装返回后保留唯一完成权。连接失败由公开 `NotifyOnCancel` 唤醒接收，
避免 Controller 保活 RPA 时只等待读取器析构造成截断上传悬挂。下载入口许可与实际租约仍分别维护。

本轮证据目录：`build/verification/http-progressive-v118/`。实现验收阶段未提交、部署或发布；
提交阶段另获用户授权，仅提交 HTTP 实现及必要配套，保留无关工作区改动，不部署或发布。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| 当前 Debug 工具链重新配置、编译独立普通服务探针并运行 `probe/verify.py` | 当前 brpc 1.18.0，最终 13/13；含三编码、chunked、头阶段拒绝、同步安装失败、分离头与正文、原路径和 HEAD | `probe-config.log`、`probe-build.log`、`probe-linked-libraries.log`、`probe-install-failure-{build,checks}.log`、`default-route-results.json` |
| `./scripts/build.sh debug` | 退出 0；正式平台及私有 Proto 编译通过 | `debug-build.log` |
| `./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_(api_.*\|application(_config\|_combined_lifecycle\|_end_to_end)?)_test$' -- --parallel 1` | 最终 8/8；包含 API 路由、服务端、正式集成、配置及应用生命周期 | `debug-platform-final.log` |
| `./scripts/run_tests.sh debug --suite fast_acoustic --regex '^dcp_fast_acoustic_http_.*_test$' -- --parallel 1` | 4/4；消费者合同、combined、control_execution、multi_node | `debug-http-topologies.log` |

首轮 Platform 选择 8 个目标，6 个通过、API server/service 失败。截断上传的取消通知已补齐；
新增集成测试客户端已按 Content-Length/chunked 真实帧尾判定完整响应，不再错误等待连接 EOF。
这两处修正后的 API 定向复验 2/2，随后完整相关选择 8/8。失败日志仍保留在 `debug-platform-tests.log`。
普通注册路径隔离、头阶段准入、实际容量归还、完整前不建 Job、接收期限不侵占业务期限、
Stop/Join 等待接收及已接纳业务尾部均由正式测试覆盖，既有下载/HEAD/背压/租约场景保留。

| S3 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh release` | 退出 0；正式平台及私有 Proto 编译通过 | `release-build.log` |
| 上表两条测试命令将 `debug` 换为 `release`，其余参数不变 | Platform 8/8、fast_acoustic HTTP 4/4，均退出 0 | `release-platform-tests.log`、`release-http-topologies.log` |
| 独立 ASan/UBSan 构建，API server/service、application、combined lifecycle | 4/4，退出 0；开启泄漏检测和错误即停 | `asan-config-final.log`、`asan-build.log`、`asan-tests-final.log`、`asan-details.log` |
| 最后新增截止时间与最后一块正文竞争用例后，三配置重编并定向执行 API server | Debug、Release、ASan/UBSan 各 1/1 CTest 目标、28/28 case，均退出 0 | `deadline-race-{debug,release,asan}-{build,tests,details}.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`，以及 `build/release` | 两模式门禁通过，退出 0；私有 HTTP Proto 未传播到公共/插件/值目标 | `dependencies.log`、`release-dependencies-final.log` |
| LLVM 18 格式检查本轮 13 个手写 C++ 文件；最后单测变更再次检查；`git diff --check` | 退出 0，完整文件范围及源码摘要另存证据 | `format.log`、`format-final.log`、`diff-check-final.log`、`source-state.json` |
| `./scripts/verify.sh tidy --mode debug src/platform/api/HttpServer.cpp src/platform/api/HttpRoute.cpp src/platform/api/HttpGateway.cpp src/platform/application/PlatformConfig.cpp` | 退出 0；存在提示级诊断，不能描述为零告警 | `tidy.log` |
| Release 接收性能探针：1/16/64 MiB × Content-Length/chunked × 并发 1/4，预热后每组 20 轮 | 12 组、600 次测量请求、60 次预热；原字节校验全部成功，失败 0，12 个服务进程正常退出 | `performance/summary.json`、`performance/results.json`、`performance/runner.log`、`performance/build_metadata.json` |

S1 探针使用当前 Debug Conan 工具链重新构建，实际链接
`.offline-env/conan-home/p/b/brpc34bda76199320/p/lib/libbrpc.so`；配置版本为 1.18.0。
无 RPA 的独立 Controller 通过公开读取接口验证同步失败通知及读取器结束，未修改依赖或正式服务。
探针复现命令如下，运行环境仅在执行独立探针时加载：

```bash
cmake -S build/verification/http-progressive-v118/probe \
  -B build/verification/http-progressive-v118/probe/compiled -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/home/ss/workspace/dcp/build/debug/conan_toolchain.cmake
cmake --build build/verification/http-progressive-v118/probe/compiled --parallel 3
source build/debug/conanrun.sh
python3 build/verification/http-progressive-v118/probe/verify.py
```

Sanitizer 在新 shell 中配置和执行，不向系统 CMake/CTest 注入 Conan 的 OpenSSL 动态库路径：

```bash
cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/home/ss/workspace/dcp/build/debug/conan_toolchain.cmake \
  -DBUILD_TESTING=ON \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined \
  -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address,undefined
cmake --build build/asan --parallel 3 --target dcp_platform_api_server_test \
  dcp_platform_api_service_test dcp_platform_application_test \
  dcp_platform_application_combined_lifecycle_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/asan --output-on-failure --parallel 1 \
  -R '^dcp_platform_(api_(server|service)|application(_combined_lifecycle)?)_test$'
```

最初 Sanitizer 配置/CTest 因系统 libcurl 与被注入的 Conan OpenSSL 不匹配而未执行，
对应 `asan-config.log`、`asan-tests.log` 保留，不能当作测试通过；清除该运行环境后才得到上表结果。
仅插桩 DCP，外部 Conan 依赖未插桩。唯一既有 `brpc::Server::StartInternal` 泄漏抑制未修改；
四目标实际匹配数分别为 service 19、server 6、application 85、combined lifecycle 12，详情保留在日志。
Release 首次依赖门禁因未编译 FastAcoustic 两个测试对象而失败，补编
`dcp_fast_acoustic_result_test`、`dcp_fast_acoustic_executor_test` 后门禁才通过；
仅补编的两个目标不计为本轮执行测试。证据为 `release-dependencies.log` 和 `release-gate-prerequisites.log`。

tidy 提示包括 `HttpServer::Impl::Dispatch` 认知复杂度 48（阈值 45）及函数大小、
Platform 配置函数复杂度/大小、既有 NodeTypes 冗余初始化。入口接收的单一完成权与顺序仍集中维护，
未为消除指标机械拆分、降低阈值或关闭告警；此项为可理解性后续建议，不是零诊断结果。

性能探针复用当前 Release API 静态库及测试目标的实际编译、链接参数，执行命令为：

```bash
python3 build/verification/http-progressive-v118/performance/prepare_probe.py --build build/release --link
python3 build/verification/http-progressive-v118/performance/run_performance.py
```

实际 Release brpc 为 `.offline-env/conan-home/p/b/brpccb059fdeebd08/p/lib/libbrpc.so`，
版本 1.18.0，SHA-256 为 `b47346043260ca3b68c137817de1c09fad4ca639dfa716da6eef18b6f29e5d4b`。
这与 S1 的 Debug 包不同；身份分别核对，不借用旧 1.17 探针或 Debug 库身份。
性能范围为 WSL 回环、HTTP/1.1 短连接、接收后逐字节校验并返回短 ACK，不包含 Gateway/Job/插件执行。
累计测量耗时 52.514 秒，服务进程 CPU 62.71 秒（含 1.335 秒正文校验）；64 MiB 观察如下：

| 帧格式 / 并发 | p50 / p95（毫秒） | 10 ms 采样 RSS 峰值（MiB） |
|---|---|---|
| Content-Length / 1 | 289.516 / 322.868 | 96.609 |
| Content-Length / 4 | 576.306 / 858.933 | 278.191 |
| chunked / 1 | 356.812 / 379.155 | 418.387 |
| chunked / 4 | 597.452 / 812.755 | 802.723 |

包含预热的最高 VmHWM 为 837.648 MiB。逻辑正文预算不覆盖 brpc/socket 缓冲及字符串扩容暂态，
不能据此宣称零拷贝、RSS 硬上限或相对旧实现的性能改善。接收直接追加最终拥有型正文并 move 转交，
结构核对确认平台没有新增业务正文解析、编码转换、重新序列化或额外整正文副本。

本轮 S1/S2/S3 的上述限定范围已完成。未执行全仓全量测试、ARM、TSan、多机实网、
同版本 Conan 依赖内部插桩或旧实现性能对照；不以本轮相关测试通过替代这些范围。
无关工作区改动保留，HTTP 实现及必要配套依用户追加授权提交；未部署或发布。

提交收口时扩大到删除 cpp-httplib 所涉及的消费者和交付脚本：Debug/Release 的 build_delivery、
target_dependencies、component_packages 三个脚本目标均通过；两个 C++ 消费者重新编译、链接后各 2/2 通过。
命令如下，两模式分别执行；证据为 `commit-consumers-{debug,release}{,-rebuild,-final,-details}.log`：

```bash
ctest --test-dir build/debug --output-on-failure --parallel 1 \
  -R '^(dcp_scripts_(build_delivery|target_dependencies|component_packages)_test|dcp_model_process_test|dcp_platform_execution_outcome_flow_test)$'
cmake --build build/debug --parallel 3 --target dcp_model_process_test dcp_platform_execution_outcome_flow_test
ctest --test-dir build/debug --output-on-failure --parallel 1 \
  -R '^(dcp_model_process_test|dcp_platform_execution_outcome_flow_test)$'
```

首条辅助检查的两个 C++ 二进制仍链接旧 HTTP 实现，其结果不作为当前源码证据；其中 Debug 的
UnclaimedTimeout 失败及 Release 通过均保留。随后重新编译并核对日志进入 ApiService/StatusService，
才采用两个消费者的最终结果。本次定向通过不撤销依赖升级专项已记录的临界期限分类历史失败。
LLVM 18 格式范围扩大到本次提交的 23 个手写 C++ 文件，Python AST 检查 9 个文件，均退出 0；
证据为 `commit-format.log`、`commit-format-files.json`、`commit-python-syntax.log`。
提交仅包含 HTTP 实现及必要迁移配套，通用重构规范、CalTL 文档改动、数据及离线缓存留在工作区。

## brpc 1.18.0 依赖升级专项（2026-10-14）

本轮仅升级 brpc；HTTP 迁移草稿依用户要求保留，路由整改另行执行。
验收使用 HEAD `4705e18e751d4a2bdb733f238f1e32b3ea9e6c7d` 的隔离源码，保留 cpp-httplib 服务、C++ 示例和原配置。
升级更新 Conan 声明、源码摘要、CMake 适配、bootstrap 和版本注释；不修改 brpc 实现源码。
TaskStream 测试切换端点时创建新 Channel，适配 1.18 不允许重复 Init 的约束，业务断言保持。

| 检查 | 实际结果 |
|---|---|
| x86_64 Debug/Release 构建及实际链接 | 两模式通过，链接对应 brpc 1.18 新包 |
| transport/platform/plugin_framework/model/fast_acoustic/scripts | Release 96/96；Debug 95/96 |
| contracts 消费者与目标依赖门禁 | 两模式各 2/2；两模式门禁通过 |
| 原 C++ 独立客户端、三拓扑、组件包及安装副本 | 两模式通过 |
| ASan/UBSan | 6 目标、78 case 有效通过，首轮夹具失败和补编复验均保留 |
| LLVM 18 格式/tidy、Python AST、bash -n、diff --check | 当前升级改动通过 |
| ARM brpc 包/ELF/运行 | 未覆盖；附加编译已停止，无后台编译 |

Debug 唯一失败为 UnclaimedTimeout。原 HEAD + brpc 1.17 的新构建在匹配完整10case组中复现同名失败，
同样返回 EREQUEST/transport_failure；根期限、RPC整数毫秒期限和服务端关闭流存在到期竞争。
此既有问题影响临界期限的失败分类及 execution_may_continue，留待另行定义到期合同，未放宽断言、未改生产期限。
不能将 Debug 95/96 或一次定向通过描述为全绿。

实际构建/测试命令、日志、独立升级补丁和文件摘要见仓库 `build/verification/dependency-upgrade-118/README.md`、
`scope.json`、`results.json`；基线对照见 `build/verification/dependency-baseline-117/outcome-full-run01.log`。
ASan 仅插桩 DCP，外部 Conan brpc 未插桩，保留唯一既有 Server::StartInternal 抑制及实际匹配数。
brpc 源码完整性和 x86_64 离线缓存补充见 `build/verification/brpc-118-upgrade/`；旧同名缓存不能替代新包证据。
本次升级不包含部署或发布；HTTP 草稿未提交。HTTP 草稿的验证结果不作为本次仅依赖升级的验收依据。


## 2026-10-14：北向 HTTP 改用 brpc 原生实现（S1 阻塞）

北向 HTTP 改用 brpc 1.17 原生渐进收发，删除 cpp-httplib 服务端、客户端与构建依赖。
保持 HTTP v4、RPC v10、两个独立 Server/端口及现行整代生命周期，不增加协议前置代理。
具体设计与资源归属见 [HTTP 模块说明](../src/platform/api/README.md)；
正文预算限定应用接收与适配，不承诺 brpc/socket 缓冲或进程 RSS 硬上限。

S1 原生能力验收发现固定 brpc 1.17.0 的 REST 映射分支没有传播 enable_progressive_read，
MethodProperty::OpaqueParams 构造也没有初始化该字段；不能把本轮实测关闭解释为受保证的默认 false。
源位置为 brpc `server.cpp` 的 OpaqueParams 构造和两处 REST AddMethod 参数构造，
本轮 REST 提交未取得渐进附件，只有请求头的提交无法在头阶段进入应用回调。
因此完整接收、应用预算和接收期限不能按适配设计成立，S1 未通过，后续阶段停止验收。
不以改业务路由、默认服务名入口或新增协议代理绕过本次阻塞；实际命令与日志由本轮运行者补齐。

验收须覆盖头阶段拒绝、Content-Length/chunked 完整接收、截断/接收期限/读取中超限断连、
入口组过载时 Jobs/探针可用、结果 chunked/HEAD/读取失败、短正文长度核验、逻辑过期租约及实际停止尾部。
新增内部 HTTP 服务注册 Proto 只允许平台适配层消费；公共/插件和值目标的直接、传递和头依赖均须检查。

本轮证据保存在 `build/verification/http-brpc-migration/`。本地 brpc `RELEASE_VERSION` 为 1.17.0，
`server.cpp` 与本轮直接下载的上游 1.17.0 源码 SHA-256 一致：
`e500bf2210ad3328f7c6bba9e83e5cdb4a6537d1769921e6eae6112c5a6f2e94`。
两处 REST 参数构造没有复制渐进接收选项，构造函数也未初始化它；完整提交的安装诊断是
`ReadableProgressiveAttachment is NULL`。源码身份及实际诊断分别见
`brpc-source-identity.json`、`dcp-http-post-debug.log`。

| 本轮实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug` | 退出 0；当前 Debug 候选及新私有 Proto 可编译，不代表行为可用 | `debug-build.log` |
| `cmake --build build/debug --parallel 3 --target dcp_platform dcp_platform_api_server_test dcp_platform_api_service_test` | 退出 0；最后所有权修正对应的候选编译通过 | `final-candidate-build.log` |
| `ctest --test-dir build/debug -R '^dcp_platform_(api_(server\|service)_test\|application_config_test)$' --output-on-failure --parallel 1` | 退出 8；3 个目标中配置通过，HTTP 服务端与集成失败；Server 用例 8/16、集成用例 2/13 通过，S1 不通过 | `final-api-ctest.log` |
| `python3 test/FastAcoustic/system/test_http_consumer_contract.py --consumer examples/FastAcoustic/HttpClientMain.py` | 退出 0；独立模拟服务驱动的 Python 合同 21/21，不替代正式 Platform 三拓扑 | `python-consumer-contract.log` |
| `./scripts/run_tests.sh debug --suite scripts --regex 'build_delivery\|target_dependencies\|verify\|run_tests_suites' -- --parallel 1` | 退出 0；非空选择 5/5，包括构建交付、依赖、离线验证及套件选择合同 | `scripts-tests.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 退出 0；生产禁链、当前目标/头闭包及动态库检查通过 | `dependencies.log` |
| LLVM18 格式、本次 20 个手写 C++ 文件及 `git diff --check` | 退出 0；范围列于证据日志 | `format-diff.log` |

当前源码是受阻的迁移候选，不能作为正式 HTTP 服务交付。按实施方案的阻塞条件停止 S1 和后续整体验收，
保留全部失败测试，没有启用内部 API、补丁 brpc 生产源码、升级版本、关闭测试或扩大抑制范围。
后续必须先修订 REST 注册方式或固定依赖约束，解决渐进接收能力后重新执行 S1，再执行 S2/S3。
本次未执行 Release 全套、Platform 三拓扑、安装副本、API/生命周期 ASan/UBSan、同版本 brpc 插桩、
ARM、TSan、多机实网及 LLVM18 tidy；先前声学、旧 HTTP 或未插桩依赖结果不能替代这些范围。
HTTP 迁移没有提交、部署或发布，保留用户已有改动。


### 同日补充：公开默认路由的隔离验证

为回答阻塞是否可解决，构建独立 brpc 1.17.0 探针，仅注册 `api/default_method` 与
`status/default_method`，不使用 REST 映射、不修改生产代码或 brpc、不访问内部 API。
普通方法配置保留 `enable_progressive_read=true`，原始 `/api/dcp/v4/*` URI 可以进入该方法。

实际命令：以 `build/debug/conan_toolchain.cmake` 配置并编译
`build/verification/http-brpc-migration/default-route-probe/compiled`；
加载 `build/debug/conanrun.sh` 后执行该目录的 `verify.py`。配置、编译、运行均退出 0。
原先一次运行因隔离探针未加载 Conan 运行环境、缺少 gflags/leveldb 动态库而退出；补齐环境后才运行成功。

探针 12/12：独立探针、三种编码的完整原始正文、chunked、只发头立即 400、分离头与正文渐进接收、
四条 HTTP v4 原始路径保持，以及 HEAD 探针。头阶段 400 在本机实测约 0.00033 秒，
此数值仅是该功能探针的观察，不是生产时延保证。
证据：`default-route-{config,build,tests,server}.log` 与 `default-route-results.json`。

这证明调整注册方式可以解决本轮 REST 接管阻塞；不证明正式 Gateway/Job 链、预算、下载及生命周期已通过。
生产实现仍使用原方案 REST 注册，S1 仍未通过。用户正在确认注册方式的调整，未据此变更生产配置或推进发布。

## 2026-10-14：公共输入支持与 FastAcoustic 配置收紧

有界 JSON 解析与三编码原文快照已归公共插件框架，FastAcoustic 只保留部署配置，内部策略在代码固定。
命令、失败与复验完整记录见 [声学实施记录](prepared-field-implementation.md#公共输入支持与配置收紧)。

| 本轮实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug` | 退出 0，三个正式程序重建成功 | `build/plugin-input-support-build.log` |
| `./scripts/run_tests.sh debug --suite fast_acoustic --suite plugin_framework --suite model --suite infra --suite scripts -- --parallel 3` | 45 项，首次 41 通过、4 项旧日志断言失败 | `build/plugin-input-support-tests.log` |
| 修正公共快照日志断言后的三拓扑 HTTP 和安装消费者定向复验 | 4/4，99.03 秒；其余 41 项未受修正影响 | `build/plugin-input-support-http-recheck.log` |
| ASan/UBSan/泄漏：公共 JSON、快照和声学执行器 | 3/3，1.87 秒，错误即停，只有既有 BrpcLeak.supp | `build/plugin-input-support-asan-{config,build,tests}.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 与 LLVM18 格式/差异 | 均通过 | `build/plugin-input-support-dependencies.log` |

本轮未覆盖 Release 全量、TSan、ARM 或多机实网；未部署。本次仅提交声学收敛与公共输入/配置精简。
验证期间另有 Platform HTTP 实现重构，
三拓扑/安装证据对应本轮已构建平台，不替代该并行重构的新源码验收，其改动保留。

提交前另对只含本轮修改的独立源码快照完成配置、三个正式程序与消费者构建、15 项定向检查
（初轮 13 通过，两个快照准备问题修正后 2/2）、核心边界 8/8、实际依赖和 LLVM18 格式。
证据为 `build/verification/fast-acoustic-commit-r61qyn__/`；保留既有 C++ 消费者/httplib，
未取入并行的 HTTP 实现、Python 消费者、AGENTS 或格式配置改动。


## 2026-10-14：接口与固定策略精简

前一阶段已提交为 `dafab5c1`。本阶段删除无效 ExecutionControlDestination 与重复 RPC 分支；
JobRegistry 直接组织结果发布和终态提交，移除固定策略回调；多项 Call 统一使用 CallOptions.maxResultSize，
CallSummary 改为 vector<CallItemSummary> 的语义别名。仓库内调用者、作者接口和现行文档同步迁移。
按后续复核移除 ExecutionControlClient 的单字段 Impl，直接 unique_ptr 拥有前置声明的 brpc::Channel；
仍为一次通道对象分配，收益是减少实现类型和访问层级。当前源码头文件有 18 处 Impl 声明。

新增回归覆盖两种多项调用的显式/继承预算和零预算拒绝，以及 fsync 阻塞期间取消胜出和物理资源归还。
相关旧回归的结果 optional 增加显式缺失分支，缺失时报告测试失败。证据位于
`build/verification/encapsulation-followup/`，汇总为 `Summary.json`。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `env OMP_NUM_THREADS=2 ./scripts/build.sh debug`，初始及追加 Channel 变更 | 两次生产构建均退出 0 | `debug-build.log`、`debug-channel-build.log` |
| `env OMP_NUM_THREADS=2 ./scripts/run_tests.sh debug --suite platform --suite plugin_framework --suite model --suite transport --xml -- --parallel 1` | CTest 73/73，64.94 秒；53 份 XML、673/673，无禁用项 | `debug-tests.log` |
| Channel 和 optional 最终变更后的九个受影响消费者定向复验 | 9/9，20.97 秒；其余未受影响结果沿用上项 | `debug-channel-tests.log` |
| 已有 ASan/UBSan 构建树：JobRegistry、WorkflowRuntime、执行服务及结果尾部 | 4/4，4.90 秒；XML 98/98 | `asan-build.log`、`asan-tests.log`、`asan-xml/` |
| 最终 Channel/optional 变更后的三个 ASan/UBSan 目标复验 | 3/3，4.16 秒；XML 57/57，工作流专项未受影响 | `asan-channel-build.log`、`asan-channel-tests.log`、`asan-channel-xml/` |
| `./scripts/verify.sh tidy --mode debug`，三个核心实现与两个相关回归编译单元；Channel 追加单 TU 复验 | 最终全部退出 0；保留既有提示级诊断 | `tidy-core.log`、`tidy-channel.log`、`tidy-registry-final.log`、`tidy-workflow-final.log` |
| `./scripts/verify.sh format`，15 个改动 C++ 文件；`git diff --check`；`python3 test/scripts/test_target_dependencies.py` | 格式/差异退出 0，依赖守卫 36/36 | 实际标准输出 |

首次直接 tidy 调用未适配 GCC 专用参数/标准库定位且误扫生成 Proto，失败日志 `tidy.log` 保留；
改用现有 verify.sh 后发现相关测试的 optional 访问，首错及未被识别的通用断言记录于 `tidy-formal.log`、
`tidy-tests.log`；显式缺失分支后的单 TU 复验通过，没有降低诊断门槛。
Sanitizer 二进制按现行 CTest command 核验插桩；泄漏检测及现有 BrpcLeak.supp 保持，无新增抑制。
本轮未执行 Release、aarch64、TSan、Conan 依赖内部插桩和全仓完整矩阵；未部署或发布。

## 2026-10-14：无收益封装简化

移除 12 处 Impl：NodeProjection、ExecutionControlChannels、ExecutionTracker、NodeSession、RegistrationSession、
PlatformApp、PluginHostApp、ModelExecutor、ModelLibrary、PayloadReceiver 及两处 Task 中转对象。
状态和私有行为直接归所属对象；Task 直接持有原 Call。源码头文件的 Impl 声明从 31 处减至 19 处。
剩余封装保留具体的协议/后端类型隔离、可移动资源或共享寿命用途；标准补充到 readability.md 的 CR07。
原有租约、回调捕获尾部、析构排空和用户已有行为修改均保留；新增两项接收器移动/覆盖回滚回归。

证据位于 `build/verification/encapsulation-refactor/`，汇总为 `Summary.json`。

| 实际命令 / 范围 | 结果 | 证据 |
|---|---|---|
| `env OMP_NUM_THREADS=2 ./scripts/build.sh debug` | 正式生产构建退出 0 | `debug-build.log` |
| `env OMP_NUM_THREADS=2 ./scripts/run_tests.sh debug --suite platform --suite plugin_framework --suite model --suite infra --suite transport --xml -- --parallel 1` | CTest 81/81，65.09 秒；61 份实际 GTest XML，714/714，无禁用项 | `debug-tests.log`、`test_reports/debug/` |
| 已有 `build/asan` 增量构建并串行运行载荷、Model、账本、登记及 App/任务生命周期 9 个目标 | CTest 9/9，3.72 秒；XML 158/158；九个现行 CTest 二进制均核验 ASan/UBSan 插桩 | `asan-build.log`、`asan-tests.log`、`asan-xml/`、`Summary.json` |
| `python3 test/scripts/test_target_dependencies.py` | 36/36 | 实际标准输出 |
| `clang-format-18 --dry-run --Werror`，本次 25 个手写 C++ 文件；精确改动范围 `git diff --check` | 均退出 0 | 实际标准输出 |

Sanitizer 保持泄漏检测和遇错停止，仅沿用 `test/sanitizers/BrpcLeak.supp`；详细日志记录实际 brpc 池匹配，
没有新增抑制。验证汇总按现行 CTest command 选择二进制，排除了旧目录中的同名历史产物。
本轮未执行 Release、aarch64、TSan、Conan 依赖内部插桩和全仓完整验证矩阵；未部署或发布。

## 2026-10-13：DCP_1012 S8 验收收口

唯一声学 protobuf v2、完整 plan+task 会话及 PreparedChildCall 作者接口已验收。
本轮保持 C++17、VERSION 5.0.0、HTTP v4、RPC v10、Model ABI、数据库与依赖版本；SDK 和最终发布仍归 S9/S10。
全部新增证据位于 build/verification/unified-1012/。入口 JSON 记录实际命令、非空选择、退出码和耗时；
完整行为、首错与未覆盖边界见统一计划 8.11。

| 实际入口 / 选择 | 验收结果 | 证据 |
|---|---|---|
| build.sh debug / release | 两模式生产构建退出 0 | s8-formal-*-production.json |
| run_tests.sh 的 environment/acoustic/plugin_framework，排除单独串行的 HTTP 三拓扑 | 每配置 36 目标；Debug 35/36 后修复 PCHIP 诊断公共头路径、1/1 定向复验；Release 36/36。XML 各 33 目标、400/400 | s8-formal-*-{selection,suites}.json、s8-formal-debug-pchip-recheck.json、s8-formal-actual-gtests.json |
| CTest 三 HTTP 拓扑，parallel 1 | Debug/Release 各 3/3（71.14 / 7.99 秒）；Single/ACT/MIX、多工况、66 叶、大正文、跨窗口父取消、清零及正常退出 | s8-cross-window-*-topologies.json/log |
| 当前独立 v2 物理消费者与冻结原参考 | 45/45，TL 误差 0；S4 BIN/TXT 4/4，TXT 最大误差 0.00047711181639442657 dB | s8-converge-original-45.json、s8-converge-original-s4.json 及对应 run 报告 |
| 独立 build/asan，严格 ASan/UBSan | 13 目标、141/141；两 codec/公开头 25、插件业务 76、作者工作流 40；实际插桩核验通过 | s8-final-asan-{build,list,tests,gtests,binaries}.json、s8-final-asan-actual-gtests.log |
| LLVM18 格式和必要分析 | 60 手写文件格式 0；最终 10 TU tidy 0，196.025 秒；未受影响生产/消费者沿用前序检查点 | s8-final-format-recheck.json、s8-final-tidy.json |
| 依赖守卫及实际构建门禁 | 39/39；Debug/Release 实际头闭包、生产禁链及动态库门禁均 0 | s8-final-dependency-unit-recheck.json、s8-final-*-dependencies-recheck.json |
| 串行组件安装 CTest | Debug/Release 各 1/1（140.57 / 50.82 秒）；独立 v2 协议消费、三组件、配置保留、Model 及卸载合同 | s8-final-*-install.json |
| 冻结证据 | 28 份科学/v1/原场景文件未改；9 份 v1 来源匹配 S7；唯一 Proto 逐字匹配附录；三配置生产 C++17 | s8-converge-frozen-integrity.json、s8-converge-contract-integrity.json |

因此当前三套模块各覆盖 39 个 CTest 目标，另加串行安装目标；没有用空选择或失败总退出码计通过。
Debug 原普通套件唯一失败的 PCHIP 诊断修复未修改插值公式、污染检查或容差。新增原格式夹具工具登记为
插件业务测试，公开/安装/生产消费者的私有头禁令保持。两次取消夹具失败分别是 Debug 工作量过大和
Release 单窗口过快完成；最终九方向跨窗口保持“已消费真实叶且仍在途”的条件和全部取消/排空断言。

最后检查只复用必要的历史证据：共享值搬移后的 18 组 1/2/4/8 线程矩阵、六单位显式 None 和未受影响 TU。
当前正式套件还再次覆盖 solver 57 与 sampled 8。两处 NativeEnvironmentFixture 换行由 LLVM18 修正，
只改变空白，独立摘要见 s8-final-fixture-format-only.json。
既有 BrpcLeak.supp 保留，无新增抑制；Linux/x86_64，aarch64、TSan、第三方库内部插桩未覆盖。
最终编码后期限复核已经实现并审查，未独立注入仅在编码中越期的故障；不把编码入口期限用例冒称该覆盖。
S9 SDK/旧文件导出和 S10 最终发布身份交付尚未实施。

## 2026-10-13：DCP_1012 S8 实施中间检查点（历史）

当前生产协议迁为唯一 acoustic_v2.proto，S8 完整会话、HTTP 与安装消费尚待收口；SDK/最终交付仍属 S9/S10。
以下是当前已完成专项，不能作为 S8 整体完成证据。所有日志与 JSON 位于 build/verification/unified-1012/。

| 实际入口 / 非空选择 | 当前结果 | 证据 |
|---|---|---|
| 三配置精确工作流目标 | Debug/Release/ASan 各40/40；期限锚点、父限幅、StopPending/CollectAll及真实排空；3TU LLVM18 tidy通过 | s8-framework-three-mode/Summary.json、s8-framework-tidy.json |
| v2 两codec及公开头三个目标 | 三配置各23/23（11+10+2）；真实PB坏输入、零presence、NOT_CALCULATED、额度分类；4生产TU+2测试TU tidy通过 | s8-codec-current-checkpoint.json、s8-codec-current-*-actual-gtests.log、s8-codec-production-tidy-repair.json、s8-codec-current-test-tidy.json |
| 当前完整采样/v2物理准备 | Debug/Release各8/8；Debug79.998秒、Release0.645秒；有限零起点及原默认规则 | s8-current-native-*-sampled.json、s8-current-native-release-actual-gtests.log |
| 当前独立v2物理消费者与原完整参考 | 两配置各6/6显式None；六种单位TL最大误差均0 | s8-current-native-*-none.json及对应run报告 |
| 原格式HTTP夹具工具 | 两配置编译通过；8文件导出、错误CLI/重复拒绝及既有文件保留通过；3TU LLVM18 tidy通过 | s8-native-fixture-export-contract.json、s8-current-native-summary.json |

codec 静态分析首轮34项错误、缺少v1参考名称空间别名、Release测试optional守卫失败和错误ASan抑制路径均保留；
修复不放宽公式、容差、夹具或检查规则。当前39项依赖脚本回归已通过，两模式实际最终门禁将随完整S8行为统一复验。
S7的提交检查点e2aab270d515e633d99d9c65964c59456da55e69及以下历史记录保留。
Linux/x86_64；aarch64、TSan、S8完整会话Sanitizer及SDK未由本专项覆盖。

## 2026-10-13：DCP_1012 S7 验收收口

S7已完成验收；本节按源码检查点区分数值保护验证与后续零起点修订，保留所有首错及复验。
声学生产仍为v1，S8—S10待实施。全部新证据位于`build/verification/unified-1012/`；
下表入口JSON保存实际命令、退出码与耗时，报告另保存非空选择、矩阵和身份摘要。

| 实际入口 / 选择 | 已取得结果 | 证据 |
|---|---|---|
| 当前Release真实物理消费者，原完整任务45场景，`--solve --threads 1` | 45/45；TL最大误差0，完整物理输入、effective参数、元数据、轴、填充、平均及裁剪逐值核对；入口3.219秒、退出0 | `s7-zero-final-original-45.json`及对应run报告 |
| 同一消费者，S4 single/ACT × BIN/TXT四组 | 4/4、24份原物理输入；BIN误差0，TXT最大0.00047711181639442657 dB；入口1.831秒、退出0 | `s7-zero-final-original-s4.json`及对应run报告 |
| 当前Release独立物理消费者，六单位显式typed None | 6/6；TL最大误差0；入口0.079秒、退出0，完整任务None仍按原Thorp默认 | `s7-zero-final-original-none.json`及对应run报告 |
| Debug最终数值二进制，逐项实际XML | solver57/57、sampled6/6；累计子进程耗时78.874/77.826秒，零失败和跳过 | `s7-numeric-final-20261013-095422/CombinedSummary.json` |
| Debug正式environment/acoustic/plugin_framework三suite普通目标，明确排除上项两数值目标 | 35/35、入口13.076秒、退出0；与上项共同覆盖37目标 | `s7-final-debug-ordinary-selection.json`、`s7-zero-final-debug-tests.json` |
| Release正式同三suite全部目标 | 37/37、入口10.907秒、退出0；含冻结18组1/2/4/8线程与三正式声学拓扑 | `s7-zero-final-release-tests.json` |
| 极小距离原失败与有限大/负接收比精准回归，Debug/Release | 各2/2、实际XML非空、退出0；原Subnormal断言与夹具未改 | `s7-scale-guard-regressions-summary.json` |
| ASan/UBSan数值保护检查点的十目标 | solver57/57、sampled6/6，其余CTest8/8及GTest46/46；十目标合计109/109，实际插桩和源/binary摘要匹配，无Sanitizer诊断 | `s7-numeric-final-20261013-095422/CombinedSummary.json`及`asan-other/Run.json` |
| 插件原模式及实际月份选择 | Mode6/6、Month3/3；正常TL误差0，真实嵌套任务键消费身份通过 | `s7-plugin-closeout-current/run-e698b74b250e42e2b813223754bddb86/WindowReport.json` |
| LLVM18格式与正式Debug实际TU分析 | core格式5/5、4TU分析0；plugin格式5/5、4TU分析0；源、适配清单与compileDB身份匹配，非阻断规模提示保留 | `s7-final-core-quality-20261013-run01/Summary.json`及上项窗口报告 |
| `python3 test/scripts/test_target_dependencies.py`；两配置实际依赖门禁 | 脚本38/38；Debug/Release门禁均退出0，16.638/17.183秒；未弱化职责或头闭包检查 | `s7-final-dependency-unit.json`、`s7-final-debug-dependencies-recheck.json`、`s7-final-release-dependencies.json` |
| 有限零起点水深、源深0/-1完整准备/codec/求解，及输入守卫 | Debug/Release各19/19（sampled8+contract11）；当前新增ASan/UBSan2/2、format3/3、tidy3/3；101×21、TL/minimum160、display100，所有日志无诊断 | `s7-origin-zero-20261013-run01/Summary.json` |
| 头修订后相关消费者完整重建、正式生产入口 | Debug/Release生产退出0，4.816/5.994秒；当前正式suite和原参考结果见上项，不重复未影响分支的已通过检查 | `s7-zero-final-*-consumers-build.json`、`s7-zero-final-*-production.json`、`s7-final-stage-summary.json` |
| 冻结科学及v1字节夹具；相关Git差异 | 24份SHA变化数0；514路径候选与实际相关差异精确匹配，`git diff --check`退出0；data及离线缓存排除 | `s7-final-fixture-integrity.json`、`s7-commit-candidates.json`、`s7-final-diff-check.log` |

Trace恢复原安全终止分支；RToIR拒绝非有限浮点比值到int的转换，
ScalePressure仅在原乘法前拒绝不可表示为float的缩放系数，正常表达式与舍入保持。
原完整场景41/45、Release36/37、模式工具键错误及职责清单顺序失败均保留原记录；
复验没有重录Expected、放宽TL容差或删除选择。场景工具当前17项通过，旧10项记录属于早期检查点。

数值冻结后只修Doxygen旧字段名；随后的真实消费者重建、格式和分析另有当前记录。
补充修复有限零水深允许条件，负水深和非有限输入仍拒绝；不改CanPropagate、公式、量化、容差或Expected。
最终3源验证期摘要稳定，原核适配清单与24夹具不变；公开头行为通过真实消费者分析。
新增ASan2项与先前109项属于不同检查点，未合并宣称当前全量；零起点之外的正常物理表达式未改。
阶段基线和限定范围提交身份保存于`s7-baseline-*`及`s7-stage-commit.json`，S8—S10仍待实施。
提交前暂存检查发现四份文本的CRLF/末尾空行；只修空白，JSON值与Python AST等价，首错及复验均保留。
用户已授权重启ubuntu-26.04，旧通道中断不计通过。
沿用已有BrpcLeak.supp，没有新增抑制或第三方内部插桩；当前Linux/x86_64，aarch64、TSan未覆盖。


## 2026-10-13：DCP_1012 S6 原环境读取检查点

原格式环境会话、完整采样、全方向区域回退、三材料与文件身份核验已验收，generic CF 保留。
声学仍使用 v1；完整原物理默认、场运算、v2 与 SDK 是 S7—S9 后续工作。

| 实际入口 / 选择 | 当前结果 | 证据 |
|---|---|---|
| `env OMP_NUM_THREADS=2 ./scripts/build.sh debug`；同入口 release | 两模式生产构建退出 0；Release 17.399 秒 | `s6-debug-build-first.json`、`s6-release-build.json` |
| Debug 正式 environment/acoustic/plugin_framework 三 suite | 首轮 32/33；唯一严格 Geo 差异失败保留；修复后精确 9/9，CTest 2.49 秒 | `s6-debug-suites-first.json`、`s6-debug-affected-recheck.json`、`s6-debug-affected-selection.json` |
| Release 同三 suite，`--xml -- --parallel 3` | 33/33，CTest 11.00 秒、入口 33.145 秒，退出 0 | `s6-release-suites.json` |
| 原读取严格消费者，Debug/Release/ASan | 每模式 18/18；原值和处理值各 1588，完整位置/索引/来源/轴同步核对；五种工具故障被拒绝 | 各模式 `verification/native-environment/run-*/Report.json` |
| 原布局梯度数据生成及完整回读 | 每次 202 文件、2025990 值；不修改 data 或冻结 oracle | Native 报告及生成器输出 |
| 原 Boost 同经度地理运算核对 | 九纬度逐 bit 相等；旧距离及仅改 Andoyer 的失败保留，未放宽严格精度 | `s6-native-andoyer-order/Meridian.json` |
| 两配置实际依赖与编译头闭包门禁 | Debug/Release 退出 0，13.823/13.799 秒 | `s6-debug-dependencies.json`、`s6-release-dependencies.json` |
| LLVM18 明确文件格式、生产及真实消费者 tidy | 通过；空 catch、optional 守卫首错和精确修复复验保留，无新增抑制 | `s6-environment-quality-*.json`、`s6-catalog-consumer-tidy-recheck.json`、各 S6 core/plugin quality 日志 |
| 独立 `build/asan` 精确七目标与七项 CTest | 构建 29.439 秒；7/7、8.060 秒、退出 0；七真实二进制及静态实现均证实 ASan/UBSan | `s6-asan-summary.json`、`s6-asan-binaries.json`、`s6-asan-tests.json` |

ASan 当轮 123 份源摘要未变，后续只有未选 CatalogTest 的 optional 守卫修订，已单目标编译、行为和 tidy 复验。
保留既有 BrpcLeak.supp；八个 Conan 共享库未内部插桩。覆盖独立会话释放、五实际来源替换/删除、
潜在回退资源和派发/消费/最终编码边界变化；没有构造 native C 读取与外部持续写入的 OS 交错。
当前为 x86_64；aarch64、TSan 未覆盖。预检 CPU 工作与真实规划预算的进一步收口归后续工况容量检查，
不新增任意 64 方位物理上限。

## 2026-10-13：DCP_1012 S5 模块边界与字段检查点

environment/acoustic 已形成公开 include 与私有 src；纯数值、业务协议和插件状态目标分离。
自有字段去单位后缀的声明、Proto、HTTP、配置、CLI 和消费者迁移已完成；值单位、原 Proto 编号、
Model ABI、数据库布局和冻结科学/字节数据保持。SDK 和声学 v2 仍按 S8/S9 后续实施。

| 实际入口 / 选择 | 当前结果 | 证据 |
|---|---|---|
| `env OMP_NUM_THREADS=2 ./scripts/build.sh debug`；同入口 release | 三正式程序构建通过；首引用遗漏、业务消费者缺依赖失败保留并修复 | `s5-debug-build-recheck.json`、`s5-release-build-first.json` |
| Debug 首轮全量，随后 `run-s5-debug-affected.py` 调用正式测试入口 | 首轮 94/115，修复旧键后当前 106/106，未变 9 项沿用实际通过；当前覆盖 115 项 | `s5-debug-full-recheck2.json`、`s5-debug-affected-final.json`、`s5-debug-affected-selection.json` |
| `env OMP_NUM_THREADS=2 ./scripts/run_tests.sh release --xml -- --parallel 3` | 最新 115/115；CTest 83.28 秒、入口 322.003 秒 | `s5-release-full-final.json` |
| Debug 受影响正式复验 | CTest 108.33 秒、入口 267.917 秒，退出 0；三声学/四工作流拓扑、真实 Model 与串行安装当前通过 | `s5-debug-affected-final.log` |
| 37 项依赖脚本单元，两模式实际 `check-target-dependencies.py` | 37/37；Debug/Release 实际门禁 0，14.204/14.088 秒；保留 Eigen 路径误判失败 | `s5-dependency-eigen-plugin-regression.json`、`s5-*-dependencies-recheck.json` |
| 独立公开头消费者，搬移与数学/Proto 属性核对 | 新两个真实消费者通过；32/32 搬移、15/15 数学正文规范化一致；v1 101 字段属性、公用 14 字段属性保持 | `s5-relocation-normalized-final.json`、`acoustic-unit-fields/math-schema.json`、`unit-fields-public-proto-properties.json` |
| LLVM18 格式与必要实际 TU tidy | 本轮明确选择通过；提示级诊断保留，没有新增抑制或机械拆分 | 各 unit-fields、`s5-platform-transport-tidy.json`、`s5-environment-boundaries-tidy-summary.json` |
| `build/asan` 精确 9 目标构建、9 项 CTest | 9/9，216.187 秒，退出 0；均确认 libasan/libubsan 链接，307 源摘要未变 | `s5-asan-summary.json`、`s5-asan-binaries.json` |
| 原科学及 v1 字节夹具 | 24 份变化数 0，既有 18 组 1/2/4/8 线程矩阵实际通过 | `s5-fixture-check.json`、Debug 首轮与 Release 全量日志 |

Platform 与公共 Plugin 配置加载器分别在一次边界检查中拒绝 25/11 个旧单位键，包含 null 和混用；
新值按原单位载入，不允许静默默认。外部 Model 包原预算键仍被实际读取，当前字段使用 Size/size。
全仓启发式替换被拒且未执行，实际改名用模块明确补丁；格式写入在证明仅空白变化后重新审批通过。
ASan 沿用已有 BrpcLeak.supp，没有第三方重插桩或新抑制；aarch64、TSan 未覆盖。
此前失败与通过均按检查点保留，不能把旧声学参考或本阶段搬移验收当作 S6—S10 已实现。

## 2026-10-13：DCP_1012 S4 完整原参考检查点

正式参考为用户确认的 `/home/ss/workspace/Global/1` 完整旧快照。隔离驱动编译原入口、
原读取、JSON 参数、地理、数值和文件输出；适配仅覆盖任务服务、路径、线程预算和中间值采集。
Global 没有 Git 仓库，修订探测退出 128，参考身份由文件摘要登记；没有伪造参考 HEAD。

| 实际范围 | 已取得的结果 | 证据 |
|---|---|---|
| 完整参考驱动：54 个 C++、178 份源/头、215 份借用头 | 最终构建退出 0；原构建失败及适配清单保留 | `s4-original-summary.json`、`s4-original-full-v2/` |
| single/ACT × BIN/TXT 四组完整入口 | 每组 4 方位、51 距离、37 层、39 文件、7548 单元；single 4 / ACT 8 份物理输入 | `s4-original-run/`、`s4-original-summary.md` |
| ACT，1 线程重复 3 次 | 原物理输入、角色 TL、读取值、元数据和文件字节摘要精确一致 | `s4-original-repeat/Report.json` |
| 原读取接口，15 个梯度/缺测/回退/材料场景 | 1504 值及来源、点数、位置、索引、轴和矩阵逐值相同；202 NC 文件共 2025990 值完整回读 | `s4-data-evidence-final.json` |
| 原 SCJS 文件读写及 JSON 映射 | 26 项检查及 7 项工具失败路径通过；四组实际驱动输出由原四类读取接口完整消费 | `s4-files-delivery-final.json` |
| 原文件 BIN/TXT 对照 | 六位有效数字文本舍入最大误差 single 0.0004697876 / ACT 0.0004771118 | `s4-files-delivery-final.md` |
| 既有科学与声学 v1 字节夹具 | 24 份摘要变化数 0 | `s4-fixture-check.json` |

真实 GEBCO_2026 与 sp_1 数据已只读冻结文件摘要、布局、轴和样本；没有复制或宣称全数据物理计算通过。
83 条映射和 30 个模式有原源码取证，观测、阵列、无传播及未计算分支的生产等价验收仍归 S6/S7。
平铺新版本的粗糙海面、单角色观测、RAM/Kraken 和缺测规则差异仅登记，不进入正式原参考。
以上结果不替代 S5 当前改动后的构建或科学回归；原参考及夹具字段名保留其冻结来源合同。

## 2026-10-13：DCP_1012 统一计划 S3 基础链路检查点

S1—S3 已收口，S4 声学完整原参考开始实施。当前生产 RPC v10、HTTP v4、项目 5.0.0、
声学 protobuf v1、数据库格式 8、Model ABI 与 C++17 保持；后续历史记录不替代本轮证据。
完整命令、非空选择、退出码、失败与复验保存于 `build/verification/unified-1012/`。

| 实际命令 / 范围 | 当前结果 | 证据 |
|---|---|---|
| `./scripts/build.sh debug`；`env OMP_NUM_THREADS=2 ./scripts/build.sh release` | 正式三程序构建通过；环境中断和错误的 `--jobs` 调用保留原失败 | `s3-debug-build.log/.json`、`s3-release-build-resumed.log/.json` |
| `./scripts/run_tests.sh debug --list`；同入口 release | 两模式均实际选择 113 项 | `s3-debug-list.log/.json`、`s3-release-list.log/.json` |
| `env OMP_NUM_THREADS=2 ./scripts/run_tests.sh debug --xml -- --parallel 3` | 最终 113/113，CTest 168.08 秒、入口 173.202 秒，退出 0 | `s3-debug-full-final.log/.json` |
| 同命令 release | 最终 113/113，CTest 83.02 秒、入口 83.155 秒，退出 0 | `s3-release-full-final.log/.json` |
| `python3 test/scripts/test_target_dependencies.py`；两模式 `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 34/34；最终实际 Debug/Release 门禁退出 0，9.812/9.457 秒 | `s3-dependency-unit.log/.json`、`s3-debug-dependencies-final.log/.json`、`s3-release-dependencies-final.log/.json` |
| LLVM 18 正式 `verify.sh format <129文件>`、`verify.sh tidy --mode debug <实际单元>` | 全格式通过；55 单元全分析加受影响修订复验无阻断，提示级诊断保留 | `s3-quality-selection.json`、`s3-quality-*.json`、`s3-format-final.log`、各 tidy 复验 |
| 独立 `build/asan` 的33项精确消费者，随后仅两项修订消费者重建/CTest | 当前覆盖为生产修复后31通过加最终2/2；原31/33、退出8的整轮保留；最终2项9.866秒、退出0 | `s3-asan-summary.md`、`s3-asan-final-*`、`s3-asan-confirmation-final-*` |
| 冻结夹具 SHA-256 逐项核对 | 24份科学/v1字节基线变化数0；两模式全量实际运行18组1/2/4/8线程科学矩阵 | `s3-fixture-check.json`、两模式最终全量日志 |

两配置全量包含三正式声学拓扑、四组 M1/大结果/取消/嵌套拓扑、真实 Model，以及 RUN_SERIAL 的
组件打包/安装。Debug/Release 组件测试分别 73.16/44.17 秒，安装消费者 0.46/0.45 秒，均通过。
XML 不覆盖脚本内部用例格式，但这些场景仍有 CTest 实际结果，不把“skip xml”误解为测试未执行。

首次中断、Debug 111/113、候选修复后辅助端73/75及精确Gate1/2均保留原失败。
修复恢复原报告与最多一份发送失败报告，由节点严格确认真实接管的一份；未知、ACK缺失及通信关闭
均不推导执行退出。新回归保留报告内容、一次执行、旧代次淘汰、原停止期限和真实资源释放。
静态修复没有宽泛抑制，Sanitizer 只沿用已有 BrpcLeak.supp，三个正式程序均证实实际插桩。
当前实际为 Linux/x86_64，aarch64、第三方共享库内部插桩、全仓 TSan 未覆盖。

## 2026-10-12：DCP_1012 统一计划 S1 阶段验收

本节记录 [DCP_1012 统一实施计划](DCP_1012_统一实施计划.md) 的当前检查点，
后续历史章节保留当时版本和结果，不替代本轮证据。当前生产 RPC 为 v10，HTTP v4、项目 5.0.0、
声学业务 protobuf v1、数据库格式 8、Model ABI 和 C++17 保持。S1/S2 已收口，S3 开始验收；
S3 的 Release 全量、整体静态分析和 ASan/UBSan 等门槛尚未执行。

证据均在 `build/verification/unified-1012/`。`run-logged.py` 保存实际命令、退出码与耗时；
初次构建、CTest、门禁失败和空测试选择均保留，只有下列最终或受影响复验可作为当前通过证据。

| 实际命令 / 范围 | 结果与覆盖边界 | 日志及命令记录 |
|---|---|---|
| `./scripts/build.sh debug` | 三个正式生产程序构建完成；此前错误生成头与生命周期服务引用已修复 | `s1-debug-build-third.log`，前两轮失败日志保留 |
| `./scripts/run_tests.sh debug --suite contracts --suite transport --suite platform --suite plugin_framework --suite model -- --parallel 3` | 75/75，25.60 秒；退出 0，命令总耗时 65.154 秒。含全 Model、四种 M1 拓扑、登记换代、取消、真实退出及迟到 ACK/确认回归 | `s1-consumers-final.log/.json` |
| `python3 build/verification/unified-1012/run-s1-script-contracts.py` | 七份脚本共 101 测试通过，无跳过；修改依赖守卫后的新单元另见下一项 | `s1-script-contracts.json`、`s1-test_*.log` |
| `python3 test/scripts/test_target_dependencies.py`；`python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 34/34；实际门禁退出 0，10.545 秒。九个公共协议与现存合同消费者继续强制验证真实编译/头闭包 | `s1-target-dependencies-unit-recheck.log/.json`、`s1-dependencies-debug-recheck.log/.json` |
| `./scripts/run_tests.sh debug --suite scripts --suite acoustic -- --parallel 3` | 首轮编译有旧迁移 self-move；修订后 27/29，两个声学 codec 因误删 v1 字段失败，退出 8；通过项含科学/线程矩阵、PCHIP、12 项脚本及实际组件打包/安装 | `s1-scripts-and-acoustic.log/.json`、`s1-scripts-and-acoustic-recheck.log/.json` |
| `./scripts/run_tests.sh debug --suite acoustic --regex codec -- --parallel 2` | 恢复声学 v1 写入/读取和真实非法版本输入后 2/2，退出 0；冻结字节、未知版本拒绝及普通消费者通过 | `s1-acoustic-v1-codecs-final.log/.json` |
| `./scripts/run_tests.sh debug --suite acoustic --regex 'calculation_.*_test' -- --parallel 2` | 恢复版本影响的正式插件及消费者重建后 6/6，退出 0；含三正式 HTTP 拓扑 | `s1-acoustic-v1-three-topologies.log/.json` |
| `env GTEST_FILTER=ModelProcessTest.CallerTimeoutKeepsActualSlotUntilAlgorithmFinishes GTEST_REPEAT=10 ctest --test-dir build/debug -R dcp_model_process_test --output-on-failure --parallel 1` | 真实 Model 门控连续十次通过，退出 0，11.762 秒；没有删除实际槽位/排空断言或放宽 TIMEOUT | `s1-model-late-ack-repeat10.log/.json` |
| LLVM 18 改动文件格式、文档静态核对及 `git diff --check` | 76 个生产文件及另两份生命周期实现、涉及测试格式通过；现行文档与本地链接通过，全部差异空白检查退出 0 | `s1-format-sources.log/.json`、`s1-plugin-source-format.log/.json`、各迁移记录、`s1-document-check.json` |

结果确认独立于计算期限，占用有界确认槽至确认或宿主停止期限；迟到完整接管 ACK 不能改写已发送报告。
未知、通信关闭和确认槽释放均不推导算法退出，`SameReport`、`CanDiscard` 及真实资源断言保持。
最初远端场景的端口监听失败及后续清理信号竞争已按真实就绪事件修正，最终四拓扑全部通过。
`--suite acoustic --regex http` 曾为空并退出 1，未作为通过证据；后续使用实际非空测试名复验。

## 2026-10-12：DCP_1012 统一计划 S2 阶段验收

合同、握手、角色回调与尾部所有权已同步正式消费者；旧 Context、SelectOperation 与保活空回调退出。
资源捕获在单端真实关闭或中转两端及转发/回调尾部结束后释放，释放完成再归还排空计数。
当前源码检查点仍保持声学 v1；S3 两模式全量、静态分析和 Sanitizer 待本轮实际结果。

| 实际命令 / 范围 | 结果与覆盖边界 | 日志及命令记录 |
|---|---|---|
| `./scripts/build.sh debug` | 正式生产程序退出 0，13.848 秒；首次缺显式时刻参数失败保留 | `s2-debug-build-first.log/.json`、`s2-debug-build-recheck.log/.json` |
| `./scripts/run_tests.sh debug --suite transport --suite plugin_framework -- --parallel 2` | 13/13，退出 0，8.143 秒；绑定、必需回调、双端 ACK 尾部、真实资源释放 | `s2-transport-lifetime-tests.log/.json` |
| `./scripts/run_tests.sh debug --suite contracts --suite transport --suite platform --suite plugin_framework --suite model -- --parallel 3` | 最终 75/75，测试 26.36 秒，入口 34.898 秒，退出 0；首次 73/75 的政策和端口失败保留并修复 | `s2-consumers-first.log/.json`、`s2-consumers-final.log/.json` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 实际目标、头闭包及消费者门禁退出 0，12.739 秒 | `s2-target-dependencies.log/.json` |
| `python3 test/scripts/test_build_delivery.py` 中三个明确端口回归 | 3/3，真实 socket 保留、逐进程释放及初始失败保留 | `s2-standalone-port-contracts.json/.log` |

## 2026-10-12：统一重构与整改 S0–S6 最终验收记录

本节记录 [统一实施计划](1011/DCP_统一重构与整改实施计划.md) 本轮实际执行的验证。
当前版本为 5.0.0、HTTP v4、RPC v9，静态身份库 Schema 8、运维投影格式 8，默认投影路径为
`platform_runtime_v8.db`；声学 protobuf v1、Model 动态库 ABI 和 C++17 保持。
S0–S6 的实现、正式消费者、必要回归和现行文档已收口；构建、科学对照、质量检查和受影响
复验结果如下。最终文档冻结后的两模式组件打包与安装专项均已完成，范围内实施及交付验收事项关闭。
以下开发检查点和历史章节保留用于追溯，其中旧版本和未完成描述属于当时状态，不是当前验收证据。

本轮证据位于 `build/unified-refactor/`，属于本机构建工件。构建及全量测试的完整命令、退出码和入口
耗时保存在 `final-debug-commands.json`、`final-release-commands.json`；表中测试耗时采用 CTest 的
`Total Test time (real)`。普通选择先通过 `run_tests.sh --list` 确认非空，Sanitizer 使用 `ctest -N`，
精确 GTest 重复先确认 `--gtest_list_tests` 包含目标用例。WSL 使用 `--exec` 直接传递参数，避免正则
中的 `|` 被额外 shell 解释。复验通过与原始全量失败分别登记，不合并为一次全量通过。

| 实际命令与范围 | 实际结果 | 本轮证据 |
|---|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 三个正式程序及 Probe 两模式构建通过，退出码 0。 | `final-debug-build.log`、`final-release-build.log` |
| `./scripts/run_tests.sh debug --list`；`./scripts/run_tests.sh debug -- --parallel 3` | 非空 113 个目标；全量 112/113，303.56 秒，退出码 8。唯一失败是 multi-node E2E 中一个 Model 进程启动时退出 1。 | `final-debug-list.log`、`final-debug-tests.log` |
| `./scripts/run_tests.sh debug --regex '^dcp_platform_multi_node_e2e_test$' -- --repeat until-fail:5` | 独立连续 5/5，7.63 秒，未再次复现。没有确定该次 Model 启动失败根因，不将它描述为已定位修复或单次全量 113/113。 | `s6-multi-node-recheck.log` |
| `./scripts/run_tests.sh release --list`；`./scripts/run_tests.sh release -- --parallel 3` | 非空 113 个目标；全量 111/113，160.69 秒，退出码 8。两项失败为 Core 结果确认/后台监视竞争回归，以及 PluginExecution 的旧短期限超时夹具。 | `final-release-list.log`、`final-release-tests.log` |
| `./build/release/test/platform/dcp_platform_execution_service_test --gtest_filter=TaskSubscriptionTest.ClassifiedFailureRequiresExactOriginalCodeAndLastConfirmationCollectsRealDrain --gtest_repeat=100` | 修正结果完整接管后取消与后台监视的收集边界，精确用例连续 100/100。保留错误原码、诊断、外部码、执行事实、旧实例拒绝及最后确认后真实排空断言。 | `s6-confirmation-release-race-before.log`、`s6-confirmation-release-race-after.log` |
| `./build/release/test/platform/dcp_platform_execution_plugin_execution_test --gtest_filter=PluginExecutionTest.CallerTimeoutPreservesUncertaintyAndActualPluginSlot --gtest_repeat=10` | 首调用异步发起并明确等待算法进入阻塞，超时后仍验证准确插件预留为 1；释放后等待真实任务收敛。连续 10/10，不再假定通信超时必然撤销插件路由，保留调用次数和 Stop 断言。 | `s6-plugin-execution-release-final.log` |
| `./scripts/run_tests.sh debug --regex '^dcp_platform_(execution_service\|execution_plugin_execution)_test$'`；同命令 `release` | 修复后两模式受影响目标分别 2/2，2.96/2.88 秒，退出码 0；覆盖 Core 全部用例和 PluginExecution 全部用例。没有再次执行全量。 | `s6-last-debug-recheck.log`、`s6-last-release-recheck.log` |
| `python3 build/unified-refactor/run_final_sanitizers.py`：复用 `build/asan`，真实选择、重建正式程序及所选目标，再执行 CTest | ASan/UBSan 35/35，60.01 秒，退出码 0。选择包含 FD、摘要、载荷、任务流、订阅、运行时、HTTP、真实 Model、三种拓扑的大结果/取消/嵌套和生命周期。 | `final-asan-commands.json`、`final-asan-selection.json`、`final-asan-list.log`、`final-asan-build.log`、`final-asan-tests.log` |
| `ctest --test-dir build/asan --output-on-failure -R '^dcp_platform_(execution_service\|execution_outcome_flow\|execution_plugin_execution)_test$'` | 最后 Core、Flow 和 PluginExecution 修改重新构建后，3/3，6.99 秒，退出码 0。 | `s6-last-asan-build.log`、`s6-last-asan-tests.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`；同命令 `build/release` | 两模式生产禁链、源码/头归属、实际头依赖、独立测试消费者和动态库门禁通过。 | `final-debug-dependencies.log`、`final-release-dependencies.log` |
| `python3 build/unified-refactor/check_final_format.py`：LLVM 18 检查本轮现存改动手写源码 | 198 个文件通过。显式排除用户要求保留的 `src/contracts/PluginContract.cpp/.h` 两文件，保留其已有尾空格及业务改动；不宣称全仓格式或整个工作区 `git diff --check` 通过。 | `final-format-selection.json`、`final-format.log` |
| 两模式全量中的 `dcp_acoustic_solver_test` | Debug/Release 分别通过，108.26/2.87 秒。18 组冻结科学夹具均执行 1/2/4/8 线程矩阵，并执行单线程坐标和全部 TL 数值的严格相等对照；线程矩阵误差按用例的 0.01 dB 门限验收。 | `final-debug-tests.log`、`final-release-tests.log`；用例 `TlReferenceTest` |
| 按 `fixtures-before.json` 登记文件逐项复核 SHA-256 | 24 个科学/字节基线文件，变化数 0；不把摘要一致代替科学计算矩阵。 | `fixtures-before.json`、`final-fixture-check.json` |
| 两模式全量中的 `dcp_scripts_component_packages_test`、`dcp_scripts_package_install_test` | 当时组件打包、组合安装与实际消费者均通过：Debug 154.06/0.47 秒，Release 81.40/0.47 秒。最终文档冻结后的专项结果另列于下一行。 | `final-debug-tests.log`、`final-release-tests.log` |
| `./scripts/run_tests.sh debug --regex '^dcp_scripts_(component_packages\|package_install)_test$' --list`，随后同选择 `-- --parallel 1`；同命令 `release` | 两模式均明确选择 2 个目标，各 2/2，119.88/80.76 秒，退出码 0。验证三组件打包、临时组合安装、公开协议外部消费者与正式进程调用；测试期间打包输入保持冻结，测试后仅补记结果。没有再次执行全量。 | `final-debug-package-list.log`、`final-release-package-list.log`、`final-debug-package.log`、`final-release-package.log`、`final-debug-package-commands.json`、`final-release-package-commands.json` |

Sanitizer 使用 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，LSan 沿用
`test/sanitizers/BrpcLeak.supp`，开启 `print_suppressions=1`，本轮没有新增依赖抑制。
完整配置和实际目标选择以 `run_final_sanitizers.py`、`final-asan-commands.json` 为准；
35 项选择加最后 3 项复验均为专项，不是全仓 Sanitizer 验收。

必要静态分析统一使用 LLVM 18 正式入口 `python3 scripts/verify.py tidy --mode debug <明确单元列表>`，
不向主编译数据库补造记录，也不跳过公共头或模板消费者。最终无阻断结论由完整选择及受影响复验组成：

- 冻结实现选择为 27 个，命令与源码摘要保存于 `s6-final-production-tidy-selection.json`。
  首轮全部处理，退出 1，仅 `PluginInvocationRpc.cpp` 空 Controller 分支有阻断；补齐边界后该单元
  正式复验退出 0，7.87 秒。原完整日志 `s6-final-production-tidy.log` 保留，复验为
  `s6-final-production-tidy-recheck.log`；其余未变单元不重复分析。
- 发布确认查询、订阅确认恢复和完整结果接管/失败分类分别有最新通过记录：
  `s6-publish-confirmation-tidy.log`、`s6-confirmation-recovery-tidy.log`、
  `s6-shared-failure-policy-tidy.log`、`s6-result-code-confirmation-tidy.log`。
  相关 `NodeExecutionClient`、`TaskInvocationClient`、`PluginTaskSubscription`、
  `NodeExecutionService`、`TaskStream` 和正式适配消费者均按实际变更复验。
- 最后三个迁移消费者的 optional 访问、标量编码初始化和未知编码测试阻断已修复。
  未知编码覆盖移至真实 protobuf 请求的序列化/解析边界，不构造越界 C++ 枚举，也不删除权限证明。
  `s6-three-consumer-tests-tidy-recheck.log` 中其余两单元无阻断，唯一剩余单元随后在
  `s6-invocation-rpc-tests-tidy-final.log` 复验退出 0；前次非零退出保留。
- Model/身份夹具和测试模板通过其真实编译消费者检查，记录为 `s6-model-tidy.log`、
  `s6-last-repairs-tidy.log`；最后 Core 竞争和 PluginExecution 夹具分别通过
  `s6-confirmation-race-tidy.log`、`s6-plugin-execution-tidy-final.log`。
  本轮所有必要最新选择均无阻断，保留提示级命名、复杂度和拥有型参数诊断，未增加宽泛抑制或降低告警。

本轮关闭的行为包括 `infra/file、crypto、storage、payload` 基础能力抽取及公共流校验、
Schema 8 的 14 条 Model 权威导入和显式迁移、
纯正文载荷与编码拒绝、HTTP v4 原始正文入口、`ForPlugin(...).Call(...)`、最高在线发布整树冻结、
Public/Internal 权限规则，以及 `PublishTask → FetchTask → 输入完整校验 → 一次授权 → ReportTaskResult`
的唯一正式交付链。业务结果、完整接管、投递确认和真实退出分别维护；确认丢失查询原任务，不重新发布
或重放计算。已删除失去正式消费者的旧主动 Execute/Unary 子调用协议及内联正文 codec。
完整结果仍直接写入调用方接收目标，根结果写最终预留文件，父 activity 内消费子结果，没有第二份完整结果数组。

此前开发阶段的失败也保留：旧协议/身份/调用夹具、发布握手缓存失效、拒绝流未启动事实、确认错误原码、
Model 短调用先于宿主正式订阅就绪，以及测试回调/optional 的阻断均经对应实现或夹具修复并实际复验。
Debug 末次 multi-node Model 启动退出 1 仍属于一次未再复现的现象，5 次独立通过不能证明其根因已消除。
本轮未新增 TSan、ARM/aarch64、多机器实网或 RSS 峰值验收；实施验收阶段未提交、部署或发布，也没有恢复旧协议转换层、
消息中间件、持久化任务队列或自动计算重放。最终文档冻结后的安装包复验已完成，S6 范围内事项关闭；
上述未复现现象及未覆盖范围仍作为验证限制保留。

验收完成后，按用户后续要求分为 S0、S1、S2–S4、S5、S6 五笔提交。暂存区逐笔执行
`git diff --cached --check`；首次检查发现新增 `legacy_registry_v7.py` 和 `task_v9.proto` 的末尾空行，
删除这些空行后通过。`python3 build/unified-refactor/check_staged_contract.py` 使用真实 Debug 编译参数，
以 C++17、`-Werror` 和 `-fsyntax-only` 验证局部暂存的 PluginContract，通过；不作为完整构建或测试证据。
用户 PluginContract 两文件的工作树字节摘要保持，独立业务和排版改动留在未暂存差异；未纳入本轮提交。
提交整理未重跑已通过且未受影响的测试，未部署或发布。

## 2026-10-12：S3 编码、冻结选择与投影开发检查点

本节记录本轮新执行的局部证据，不代表 S3 整阶段或 5.0.0 最终验收。公共业务载荷已删除
`PayloadSchema`，相关平台测试迁到 RPC v9、操作输入/输出编码和根冻结发布快照；投影格式为 8，
默认路径为 `platform_runtime_v8.db`。HTTP v4、作者 `ForPlugin` 和系统拓扑夹具正在同步。
S4 正在改正式订阅链，受影响组件必须在其收口后重新构建和验证。

所有平台选择均先用同参数 `./scripts/run_tests.sh debug --list --suite platform --regex ...`
确认非空，再通过正式测试入口增量构建。以下“通过”是所列目标分别通过后的合计，不描述为一次全量通过。

| 实际命令与范围 | 实际结果 |
|---|---|
| `./scripts/run_tests.sh debug --suite platform --regex 'projection_runtime_db\|node_directory\|plugin_release_catalog\|job_task_tree\|execution_wire_contract'` | 5 个目标构建完成，初轮 4/5；新增目录过期测试的等于阈值假设与现行严格大于规则不符。改为 11 ms 后 `--regex '^dcp_platform_node_directory_test$'` 复验 1/1，14 个用例通过。五目标共 65 个 GTest 用例。 |
| `./scripts/run_tests.sh debug --suite platform --regex 'job_registry\|job_values\|job_service\|job_task_coordinator\|node_control_rpc\|node_control_client\|job_task_rpc_support\|node_task_rpc_binding'` | 8 个目标编译完成，初轮 5/8。Registry、JobService、JobTable、TaskCoordinator、TaskRpcBinding 通过；其余三目标测试端仍硬编码协议 8，已经同步有效版本 9。 |
| `./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_job_task_rpc_support_test$'` | 协议常量修正后 1/1，7 个用例通过。 |
| `./scripts/run_tests.sh debug --suite platform --regex '^dcp_platform_job_task_coordinator_test$'` | 新增 Public 跨插件、Internal 仅 ID 声明及根快照发布失效不回退回归后 1/1，20 个用例通过。 |
| `python3 build/unified-refactor/platform_test_case_count.py` | 从 11 个已构建 GTest 的 `--gtest_list_tests` 核实累计 133 个用例；这 11 个目标均有上述本轮实际通过记录。 |
| `python3 test/scripts/test_dcpctl_status.py` | 6/6，覆盖投影默认格式 8、只读字节与修改时间保持、标记不匹配、损坏/缺失/忙碌及进程事实分离。 |
| `python3 build/unified-refactor/projection_v8_check.py` | 使用正式投影 SQL 在临时目录建库，验证 json/protobuf 编码列、只读字节和修改时间保持、旧格式拒绝。首次事务内 checkpoint 失败，明确提交后修正并通过。 |
| `./scripts/verify.sh format src/platform/projection/{RuntimeDb.cpp,RuntimeDb.h,RuntimeDbOptions.h} test/platform/projection/unit/RuntimeDbTest.cpp`；`./scripts/verify.sh tidy --mode debug src/platform/projection/RuntimeDb.cpp` | LLVM 18 所选文件通过；既有 Initialize 大小/复杂度和 NodeTypes 冗余初始化提示保留，未改变告警等级或为指标拆分职责。 |
| `python3 -m py_compile test/scripts/test_standalone_e2e.py test/scripts/test_model_cli.py test/platform/application/system/test_m1_workflow.py` | 三个脚本语法通过；不当作实际运行或拓扑验证。 |

投影回归覆盖匹配版本 7/8 的受管标记允许重建为格式 8、版本标记混用及未知库保留、操作编码列、
未知编码失败和整事务回滚。目录与任务树回归覆盖语义版本排序、最高发布缺操作/容量不降级、
冻结快照不随新快照变化、失效后明确失败及子孙共享根快照。

NodeControlRpc/Client 的版本夹具修正后重跑因当时 S4 正在修改的生产 RPC/条件变量实现未编译完成而中断，
不计为通过；HTTP v4 集成和三拓扑、本轮全量 Debug/Release、两模式依赖门禁、Sanitizer 及科学线程矩阵
尚未形成此检查点的新证据。旧章节的通过记录不替代本轮验收。

## 2026-10-12：统一整改 S0/S1/S2 与纯正文载荷搬迁检查点

统一计划位于 [实施计划](1011/DCP_统一重构与整改实施计划.md)。S0/S1/S2 已完成；S3 仅完成纯正文搬迁子阶段，软件仍为 4.0.0、HTTP v3/RPC v8，静态身份库已经升级 Schema 8，运维投影仍为格式 7。全链路 schema 删除、新入口、冻结选择及订阅尚未完成。

实际验证如下，阶段结果仅覆盖当时改动，不当作整套 5.0.0 验收：

| 实际命令与范围 | 结果 |
|---|---|
| S1 `./scripts/build.sh debug`；`./scripts/run_tests.sh debug --suite infra --suite payload --suite transport --suite platform --suite plugin_framework --suite model -- --parallel 3` | 三个正式程序构建通过；76/76，27.71 秒。此时 payload 测试尚未迁入 infra。 |
| S1 Release 专项 `./scripts/run_tests.sh release --regex '^dcp_(infra_(file_descriptor\|sha256\|log_macro)\|model_package)_test$'` | 明确选择并通过 4/4，覆盖 Release 日志消除、FD、摘要和 Model 包。 |
| S1 实际声学 inspect 与可执行文件的独立 hashlib SHA-256；24 个科学/字节夹具摘要对照 | 一致，原夹具未修改；不等同于重新执行科学线程矩阵。 |
| S2 `python3 test/scripts/test_generate_plugin_db.py` | 16/16，权威 14 条目录、组合冲突、幂等、摘要绑定、迁移预演、失败及备份保护。 |
| S2 `./scripts/run_tests.sh debug --suite contracts --suite model --suite plugin_framework --regex 'plugin_id\|identity_resolver\|model' -- --parallel 3` | 6/6，12.25 秒；optional 显式检查调整后身份及真实 Model 两目标复验 2/2。 |
| S2 `./scripts/run_tests.sh debug --suite scripts --regex component_packages -- --parallel 1` | 初次旧 Model 夹具身份导致失败；同步组合身份和明确绑定后复验 1/1，116.73 秒。安装仅在测试临时目录。 |
| 纯正文搬迁 `./scripts/build.sh debug`；`./scripts/run_tests.sh debug --suite infra --suite transport --suite platform --suite plugin_framework --suite model -- --parallel 3` | 正式构建通过；76/76，27.78 秒，包括文件载荷、根/子结果、三拓扑和真实尾部。 |
| `python3 test/scripts/test_target_dependencies.py`；`python3 test/scripts/test_run_tests_suites.py --source-dir . --build-dir build/debug` | 33/33；11/11，旧 payload suite 退出，新载荷测试归 infra。 |
| 各检查点 `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`、LLVM 18 所选文件 format 与关键单元 tidy | 通过；纯正文搬迁六个关键实现单元无阻断。保留提示级诊断，不按复杂度机械拆分。 |

质量选择及日志在 `build/unified-refactor/`。S1 tidy 初轮 FD 测试的移动后读取诊断、S2 两个测试的 optional 诊断均通过表达式或显式分支修正并复验，没有新增抑制。WSL 正则转发失败及构建失败不计通过，后续命令使用直接参数执行。

本检查点未新增全量 Release、ASan/UBSan、完整科学线程矩阵、TSan、aarch64 或多机实网结论，未提交、部署或发布。S1 的 `git diff --check` 曾通过；其后用户并发修改 PluginContract 的格式及业务规则，本次仅经明确回复移除未使用日志头，其余改动保留，不宣称当前整个工作区格式通过。

## 2026-10-12：任务载荷与执行交付最终收口

实现和完整行为已完成，未提交、部署或发布。最终调用链统一使用 RPC v8；HTTP v3、声学 protobuf v1、
Model ABI、数据库 schema 7 保持。新配置见 reference.md；运行组件需整体升级，旧缓存不恢复任务。

实际证据均在 `build/task-payload-refactor/`，不把历史批次作为最终通过证明：

| 实际命令与范围 | 实际结果 | 日志 |
|---|---|---|
| `./scripts/build.sh debug`；`./scripts/run_tests.sh debug -- --parallel 3` | 正式构建通过；全量 106/107，283.86 秒，唯一失败是打包期间文档被修改 | final-debug-build.log、final-debug-tests.log |
| `./scripts/run_tests.sh debug --regex '^dcp_scripts_component_packages_test$'` | 文档稳定后打包、组合安装、HTTP 消费复验 1/1，124.77 秒；未写成单次全量 107/107 | final-debug-package-recheck.log |
| `./scripts/build.sh release`；`./scripts/run_tests.sh release -- --parallel 3` | 正式构建与全量 107/107，175.72 秒 | final-release-build.log、final-release-tests.log |
| Debug/Release 精确选择 `dcp_transport_execution_codec_test` | 分别 1/1，包含 64 KiB 临界、超限、调用方更小预算及纯交付元数据 | final-inline-boundary-debug.log、final-inline-boundary-release.log |
| 既有 ASan/UBSan 重建十个载荷/通信/任务/运行时目标和 Platform/插件夹具，再运行十目标与十二种正式进程场景 | 22/22，24.00 秒，泄漏检查沿用 BrpcLeak.supp，无新增抑制 | final-asan-build-third.log、final-asan-tests.log |
| 最后补齐旧 UUID 代次缓存清理：Debug/Release 存储、PlatformApp、PluginHost 和三种大结果拓扑 | 两配置分别 6/6；Debug 最后读取者退出断言再精确复验存储 1/1 | generation-cleanup-debug.log、generation-cleanup-release.log、generation-cleanup-debug-final.log |
| 上项改动的 ASan/UBSan 存储与十二种进程场景 | 13/13，23.64 秒；活动 FileLease 保留目录锁，旧受管文件清理不影响活动读取、普通文件、非受管目录或目录符号链接 | generation-cleanup-asan-build.log、generation-cleanup-asan-tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/{debug,release}` | 两模式生产禁链、源码/头归属、实际头闭包、独立消费者与动态库检查通过 | final-debug-dependencies-accepted.log、final-release-dependencies-accepted.log |
| LLVM18 `verify.sh format` 选择本次改动手写文件；`git diff --check` | 137 个本次修改手写文件通过 | final-format.log |
| LLVM18 `verify.sh tidy --mode debug` 选择 FileStore、Payload、TaskStream、ExecutionCodec、JobRegistry、TaskCoordinator、PlatformConfig、PluginProcessOptions，最后 FileStore 再复验 | 无阻断；复杂度和必要拥有参数提示保留，未降低告警或新增抑制 | final-tidy.log、generation-cleanup-tidy.log |

删除后首次 Debug 全量 102/107 中，五项失败来自仍返回版本 7 的测试对端及旧模块依赖门禁清单。
对端与门禁按 v8/current modules 修正，未降低身份校验；最终全量除打包时序之外通过。
本次完整业务覆盖包含大输入/结果、根/子回传、同实例/跨插件/远程拓扑、嵌套/取消、零字节调用、
拒绝握手、容量/期限、回调重入和真实通信尾部；保留原队列与信用上限，没有恢复或重新投递执行。

最终缓存补充晚于两次全量，由上述两配置六目标和 ASan 十三目标覆盖，未将它描述为后续再跑全量。
未新增 TSan、aarch64 或多机实网结论。历史失败和复验日志保留。最后仅同步 v8 注释、诊断和帮助文本，两模式全部正式程序再次编译通过（final-debug-comment-build.log、final-release-comment-build.log）。


## 2026-10-11：任务载荷重构阶段一

实现进度及剩余范围见 [任务载荷重构记录](DCP_1011_任务载荷与执行交付重构方案.md#实施进度)。
本阶段新增本地 Payload/Receiver 和 FileStore 增量写入，原数据链与 Job 存储共用该实现；
Compute 任务记录可直接拥有本地文件，取得执行槽后按独立内存预算读取。
RPC v7 输入准备和远端结果发布链仍在使用，以下证据不表示新的网络交付链完成。

实际日志位于 `build/task-payload-refactor/`：Debug 正式构建通过，最终正式全量测试 108/108
（`debug-all-recheck.log`，211.55 秒）；相关八目标专项通过；既有 ASan/UBSan 四目标 4/4
（载荷、Compute、Job Registry/结果存储），泄漏检查仅沿用既有 BrpcLeak.supp。
Debug 依赖门禁通过，四个实现编译单元 LLVM18 tidy 无阻断，17 个改动手写文件格式和差异检查通过。
首次 C++17 编译和格式阻断均修正后复验，失败日志保留。未执行 Release、TSan、aarch64 或多机实网。

## 2026-10-11：流交付组件与根结果接收

TaskStream 真实 brpc 连接测试覆盖 15 个用例；JobRegistry 可将接收正文直接写入已预留的根结果文件。
客户端、服务端分别维护阶段；无正文阶段使用枚举，只有实际持有载荷或接收资源的阶段使用 variant 分支。
会话不含 lifetime 自保活成员，WaitDrained 包含发送工作项与回调尾部。

日志位于 `build/task-payload-refactor/`：`./scripts/build.sh debug` 通过；
`./scripts/run_tests.sh debug -- --parallel 3` 全量 109/109（`stream-debug-all.log`，212.48 秒）。
其后仅收敛 TaskStream 阶段表示，正式测试入口精确选择该目标重建复验通过
（`stream-enum-final-debug.log`）；既有 ASan/UBSan 配置对载荷、流组件和 JobRegistry 三目标 3/3，
阶段表示调整后再重建复验流目标 1/1（`stream-asan-final-tests.log`、`stream-enum-final-asan.log`）。
泄漏检查仅沿用既有 BrpcLeak.supp。依赖门禁及选定实现的 LLVM18 检查通过，首次阻断修正后复验。

这些入口尚未接入正式 Platform/插件调用链，生产仍使用 RPC v7 及远端引用，不能据此宣称 v8 交付迁移完成。
未新增 Release、TSan、aarch64 或多机实网证据。进度及剩余范围见
[重构记录](DCP_1011_任务载荷与执行交付重构方案.md#流交付组件与根结果接收)。

## 2026-10-11：Platform / Plugins 架构整改

实现及行为对应关系见 [本轮审查与实施记录](reviews/platform-plugins-architecture-2026-10-11.md#整改实施记录)。
本轮覆盖退出报告确认、登记拒绝、独立停止尝试、整代期限和保活、根/子绑定事务、工作流结果槽位、
共同候选结果/进度规则、有界事实收敛、控制通道及两种正式进程的公共政策。
HTTP v3、RPC v7 字段、数据库 schema 7、声学 protobuf v1、Model ABI 和 C++17 保持。
作者进度阶段收紧到已有合同的非空/128 字节；内部 reporter 返回 bool，停止接口补充显式绝对期限。

以下日志均位于 `build/reviews/platform-plugins-2026-10-11/`，属于忽略的本机构建工件。

| 实际命令及选择 | 最终结果 | 日志 |
|---|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 两模式正式程序通过，后续测试入口重建最终消费者 | final-debug-build.log、final-release-build.log |
| `./scripts/run_tests.sh debug -- --parallel 4` | 最终全量 107/107，215.88 秒 | accepted-debug-tests-recheck.log |
| `./scripts/run_tests.sh release -- --parallel 4` | 全量 107/107，111.91 秒 | accepted-release-tests.log |
| `./scripts/run_tests.sh release --suite platform --suite plugin_framework --suite model --suite acoustic -- --parallel 4` | 后续静态检查修正的全部受影响模块 83/83，30.35 秒 | accepted-release-consumers.log |
| Debug 精确选择 JobService、TaskCoordinator、NodeExecutionService，`--repeat until-fail:10 --parallel 1` | 三目标各连续 10 轮通过 | final-tail-repeat-debug.log |
| 既有 ASan/UBSan 配置重建并运行下列 13 个消费者 | 最终 13/13，19.12 秒 | accepted-asan-recheck.log |
| 最后仅 TaskTree optional 借用表达及准备失败测试夹具调整，Debug/Release/ASan 精确重建两个 Job 目标并测试 | 三配置分别 2/2 | final-debug-last.log、final-release-last.log、final-asan-last.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/{debug,release}` | 两模式生产禁链、源码归属、实际头闭包、独立消费者及动态库检查通过 | final-debug-dependencies.log、final-release-dependencies.log |
| `./scripts/verify.sh format` 显式选择全部改动手写 C++ 文件；`git diff --check` | 通过，含新增源码和两个消费者辅助头 | final-format.log |
| `./scripts/verify.sh tidy --mode debug` 选择 31 个改动编译单元，阻断修复后复验受影响单元 | 初次 8 项阻断；修正完成准备、optional 借用、辅助头 move/override 后，受影响及补回归的 9 个单元最终复验通过 | final-tidy.log、accepted-tidy.log |
| 既有 TSan 配置，七目标专项及三个核心目标精确复验 | Runtime、ComputeRuntime、TaskTree 3/3；其余四目标报告竞争，不能宣告全链通过 | final-tsan.log、tsan-core-recheck.log、tsan-native-lifecycle.log |

首次 Debug 与 Release 全量均为 105/107：两模式的 JobService 捕获尾部用例失败，另分别为正式声学远端
和同实例嵌套进程的停止未排空。修复前输出保留于 `final-{debug,release}-tests.log`，没有将失败批次当作通过。
完成通知允许移出自己的捕获，TaskCoordinator 现在先准备保活副本再接管完成权，取消之后仍覆盖真实通信尾部；
捕获准备失败时交付一次失败且不领取预留。NodeExecutionService 分别维护插件主动退出报告和上游接管，
轮询先获得 Drained 不会丢掉插件尚未取得的确认；同时等待旧查询尾部，避免 Stop 越过期限执行阻塞 Join。
正式回归覆盖这三种竞争，最终全量及消费者验证均包含真实 Model 动态库、声学三拓扑、嵌套/取消/数据流程。

静态检查首次指出接管参数在构造失败路径可能已被移走、optional 在多次函数调用/迭代器别名间难以证明有效，
以及两个现有测试辅助头的 move/override 问题。保活副本改为先准备后移动接管，增加实际失败回归；
optional 使用明确稳定借用，辅助头先领取消息再移动候选值并标明 override。
新失败回归第一次错误地断言 void 返回，已修正并在三配置执行；原失败日志保留。
提示级命名、必要参数和 GTest 宏复杂度保留，没有新增抑制或降低 `-Werror`。

ASan/UBSan 构建选择 `dcp_plugin_{runtime,compute_runtime,workflow_runtime,host_lifecycle}_test`、
`dcp_platform_{application,application_combined_lifecycle,execution_lifecycle,execution_service,
job_task_coordinator,job_task_tree,execution_plugin_release_catalog,execution_outcome_flow}_test` 和
`dcp_acoustic_workflow_test`。实际构建以 `cmake --build build/asan --parallel 3 --target` 显式传入上述 13 个目标；
测试命令如下，环境参数见后文：

```bash
ctest --test-dir build/asan --output-on-failure --parallel 1 --timeout 90 \
  -R '^(dcp_plugin_(runtime|compute_runtime|workflow_runtime|host_lifecycle)_test|dcp_platform_(application|application_combined_lifecycle|execution_lifecycle|execution_service|job_task_coordinator|job_task_tree|execution_plugin_release_catalog|execution_outcome_flow)_test|dcp_acoustic_workflow_test)$'
```

沿用 `-fsanitize=address,undefined -fno-omit-frame-pointer`、
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，LSan 只使用既有 `test/sanitizers/BrpcLeak.supp`。

TSan 沿用 `-fsanitize=thread -fno-omit-frame-pointer` 和 `TSAN_OPTIONS=halt_on_error=1`。
当前 Conan brpc/bthread 库未完整插桩，四个目标的诊断涉及依赖内的任务队列，以及受 bthread::Mutex 保护的
NodeDirectory/PluginCatalog 访问；独立筛选节点生命周期仍出现后者诊断。
已核对相关生产读写使用同一目录同步边界，但当前配置无法区分同步不可见与真实竞争，不判定为无竞争，
也未加抑制。完整 bthread 并发验证需要后续配置匹配的插桩依赖，属于本轮验收的明确限制。
未执行 aarch64 实机、多机实网、生产规模吞吐/故障矩阵或额外科学参考重放；本轮按 S1–S6 分阶段提交，未推送、部署或发布。

### 分阶段提交的追加验证

各阶段从整改起点及当前阶段内容组成独立源码快照，使用正式依赖和目标验证，主工作区源码不切换。
目录为 `build/reviews/platform-plugins-2026-10-11/commit-stages/validation/{source,build}`，实际配置命令为：

```bash
cmake -S build/reviews/platform-plugins-2026-10-11/commit-stages/validation/source \
  -B build/reviews/platform-plugins-2026-10-11/commit-stages/validation/build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DCMAKE_TOOLCHAIN_FILE=/home/ss/workspace/dcp/build/debug/conan_toolchain.cmake \
  -DDCP_USE_CONAN=ON -DBUILD_TESTING=ON
```

构建以 `cmake --build <上述 build 目录> --parallel 3 --target` 传入下表所列目标；
CTest 使用 `--test-dir <上述 build 目录> --output-on-failure --parallel 1 -R '^(<对应测试完整名称的或关系>)$'`。
实际编排命令是本地 `python3 build/reviews/platform-plugins-2026-10-11/validate_stage_commit.py <阶段号>`，
脚本和快照只保存在忽略目录；历史提交本身保存已验证源码，不依赖这些临时文件。

| 阶段 | 正式目标选择 | 结果 |
|---|---|---|
| S1 | PluginRuntime、ComputeRuntime、HostLifecycle、PluginCatalog、NodeExecutionService | 5/5，3.19 秒 |
| S2 | HostLifecycle、PlatformApp、CombinedLifecycle、PlatformExecutionLifecycle、NodeExecutionService、TaskCoordinator | 6/6，7.75 秒 |
| S3 | TaskCoordinator、TaskTree、JobService、NodeExecutionService、ExecutionOutcomeFlow | 5/5，1.50 秒 |
| S4 | PluginRuntime、ComputeRuntime、WorkflowRuntime、HostLifecycle、RuntimeRpc、AcousticWorkflow | 6/6，4.06 秒 |
| S5 | ModelProcess、PluginProcessOptions、NodeExecutionService、PlatformApp、NestedSameInstance、AcousticCalculation 三拓扑 | 最终 8/8，21.97 秒 |

测试目标为现有 `dcp_*_test`。S5 同时重建 `dcp_platform`、`dcp_model`、`dcp_acoustic`、`dcp_plugin_probe`、
`dcp_m1_plugin_fixture` 及测试声明的 `dcp_environment_fixture_tool`、`dcp_acoustic_result_consumer`。
首次遗漏环境夹具、第二次遗漏结果消费者，两批声学三拓扑均未通过；补齐正式辅助目标后完整选择 8/8。
这些失败属于独立验证目录的构建选择错误，没有修改生产行为，失败日志一并保留。
所有日志为 `commit-s1-validation.log` 至 `commit-s4-validation.log`、`commit-s5-validation-final.log`；
前两批 S5 输出为 `commit-s5-validation.log`、`commit-s5-validation-recheck.log`。
此追加验证证明中间提交可独立编译和运行所选行为，不扩大为每个中间提交的全仓或 Sanitizer 验证。

## 2026-10-11：Platform 整代所有权与能力装配

PlatformApp 的 Components 清单已移除。App 维护生命周期锁、准入及并发停止尝试，PlatformGeneration
维护整代公共数据、RPC 监听、跨能力绑定和排空顺序；ControlRuntime/ExecutionRuntime 在 application
目标内完整拥有各自能力，远端控制绑定整体拥有通信目标及客户端。节点会话和控制端口在角色服务启动前
建立，投影线程移至显式启动，插件变化不再经过晚绑定 reportTarget。
Close 的北向/执行准入关闭与 Drain 的任务树、数据、代理关闭分别表达；实际退出报告确认前保留控制通道。
停止或启动回滚未排空时保留整代并拒绝重启。公共业务接口、HTTP v3/RPC v7、Model ABI 和数据库 Schema 保持；
既有启动故障观察点新增 kBindings 边界，不新增 YAML 配置或生产注入端口。

| 实际命令与范围 | 结果 | 日志，位于 build/ |
|---|---|---|
| `./scripts/build.sh debug`，最终测试选择增量重建正式程序和消费者 | 通过 | platform-generation-debug-build.log、platform-generation-debug-platform-final.log |
| `./scripts/run_tests.sh debug --suite platform -- --parallel 1` | 最终 53/53，31.10 秒；包括本地/跨插件/远端真实进程的数据、M1、取消和嵌套任务 | platform-generation-debug-platform-final.log |
| 既有 ASan/UBSan 配置重建并运行三个生命周期消费者，见下文 | 最终 3/3，7.62 秒 | platform-generation-asan-final-build.log、platform-generation-asan-final-tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、文件归属、实际头闭包和独立消费者通过 | platform-generation-dependencies.log |
| `./scripts/verify.sh format` 显式选择本次十个手写 C++ 文件；`git diff --check` | 通过 | 实际工具输出 |
| `./scripts/verify.sh tidy --mode debug` 选择 PlatformApp、PlatformGeneration、ControlRuntime、ExecutionRuntime 及 PlatformAppTest | 首次唯一布局阻断修正，两个受影响单元复验通过；其余单元无阻断 | platform-generation-tidy.log、platform-generation-tidy-recheck.log |

新增回归逐一覆盖三角色的适用启动边界：绑定、插件目录、任务服务、控制能力、RPC、登记、HTTP 和 ready。
每次故障都检查回滚后同端口重新启动、可用状态和下一代身份；另以结果目录被普通文件占用，验证控制能力
部分构造失败后投影 owner、公共数据资源及端口能够释放并重新建立。原有真实执行未退出、启动回滚未排空、
子调用代理捕获析构阻塞、Close/Stop 和并发重启场景继续由正式集成测试验证。

ASan 构建命令为 `cmake --build build/asan --parallel 3 --target dcp_platform_application_test
dcp_platform_application_combined_lifecycle_test dcp_platform_execution_lifecycle_test`；CTest 使用
`--test-dir build/asan --output-on-failure --parallel 1 -R '^dcp_platform_(application(_combined_lifecycle)?|execution_lifecycle)_test$'`。
沿用 `-fsanitize=address,undefined -fno-omit-frame-pointer`、
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，LSan 只使用既有 `test/sanitizers/BrpcLeak.supp`。

首次 tidy 指出内嵌 brpc::Server 强对齐造成整代对象过量填充，已改为独占持有，并保持 Server 先于 RPC 服务析构。
提示级 const 成员命名仍遵守仓库成员命名规则，必要构造参数和 GTest 宏复杂度提示保留；没有新增抑制或降低告警。
未执行全仓全部测试、Release、TSan、性能测量、多机或 ARM 实机；未部署或发布。本节为提交前验证记录，用户已有数据及离线缓存保留。

## 2026-10-10：contracts/data 功能收敛及 RPC v7

当前公共合同按插件、载荷、执行收拢；来源分类及公共adapter删除，静态加载adapter保留。
公共与平台内部RPC均为v7，静态身份和受管投影均为schema7；HTTP路径保持v3，声学protobuf v1和Model ABI保持。
data错误映射位于存储目标，直接使用steady_clock，内部清理故障从饱和计数推导。

本轮实际Debug/Release正式构建通过。Release全量107/107；Debug全量105/107后，两个旧协议版本夹具修正
并精确复验2/2，最终107项均已覆盖通过。两模式实际依赖门禁通过；LLVM18格式143文件通过。
22个关键tidy单元的测试optional阻断修正后复验通过；ASan/UBSan及LSan专项首轮15/15。
原失败输出保留，不称失败批次全量通过。命令、日志、最终输入复验与未覆盖范围见
[本轮实施记录](remediation/contracts-data-convergence-2026-10-10.md)。
文档冻结后只复验受影响组件包，不重复已经有效的行为选择。未执行TSan、性能矩阵或aarch64实机，未部署或发布。

## 2026-10-10：载荷不变量、临时数据索引与执行结果值

ExecutionPayload 以 InlinePayload/DataReference 私有互斥分支维护唯一 schema，PayloadSchema 移至独立窄头。
ExecutionOutcome 改为公开成功/失败值分支，移除逐字段访问器；ExecutionFact 表达未说明、未启动或可能继续。
调用者先选择分支再读取字段，错误码映射、有限诊断清空及执行事实更新直接维护原失败值。
PublishedObject 保持紧凑结构，完整引用和 Ready 在 Store 同一锁内提交，不增加字段私有化及访问器转发。

ProducerDataStore 按目标直接判断期限，并在底层文件租约获取后复核发布和请求期限。
对象/租约分别维护有序到期索引，taskId 索引覆盖发布权及仍存活的获取租约；根取消保留单次扫描。
登记及索引在同一锁内建立/移除，分配异常回滚，最后资源使用者在锁外归还文件、容量和来源保活。
本轮迁移公共 C++ 值接口并重编 Platform/Plugin 消费者；RPC v5、HTTP v3、声学 protobuf v1、Model 算法 ABI 和数据库 Schema 保持。

| 实际命令/范围 | 结果与日志（相对 build/） |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 两配置正式程序通过；data-outcome-debug-production.log、data-outcome-release-production.log |
| `./scripts/run_tests.sh debug --suite contracts --suite data --suite transport --suite platform --suite plugin_framework --suite model -- --parallel 1` | 71/71；data-outcome-debug-accepted.log |
| 同一消费者选择的 Release，`--parallel 2` | 71/71；data-outcome-release-final.log；最后仅测试采样顺序修正，受影响的 ComputeRuntime 下行独立复验 |
| `./scripts/run_tests.sh debug --suite acoustic --regex '^dcp_acoustic_(workflow\|section_executor\|section_codec\|calculation_json)_test$' -- --parallel 2` | 4/4；data-outcome-acoustic-final.log |
| `./scripts/run_tests.sh {debug,release} --suite plugin_framework --regex '^dcp_plugin_compute_runtime_test$' -- --parallel 1 --repeat until-fail:{20,10}` | Debug 连续 20 次、Release 连续 10 次通过；data-outcome-compute-debug-repeat.log、data-outcome-compute-release-repeat.log |
| 既有 ASan/UBSan 配置，构建并运行 13 个合同/数据/通信、Job/Task、节点数据解析及插件运行时消费者 | 13/13；data-outcome-asan-accepted.log；实际目标及参数见下文 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/{debug,release}` | 生产禁链、实际头闭包、独立消费者及动态库检查通过；data-outcome-debug-dependencies.log、data-outcome-release-dependencies.log |
| `./scripts/verify.sh format` 本轮 51 个手写文件 | LLVM 18 通过；data-structure-format-files.txt、data-structure-format.log |
| `./scripts/verify.sh tidy --mode debug` 关键生产及测试单元 | 13 个不同编译单元无阻断；data-outcome-tidy-final.log、data-outcome-callers-tidy.log、data-outcome-compute-tidy.log；既有复杂度、冗余初始化等提示保留，不按指标拆分 |
| `git diff --check` | 通过 |

ASan/UBSan 使用 `cmake --build build/asan --parallel 3 --target` 构建以下目标，再以精确同名正则运行 CTest：
`dcp_contracts_execution_contract_test`、`dcp_data_producer_store_test`、`dcp_data_read_lease_test`、
`dcp_transport_execution_v5_codec_test`、`dcp_platform_node_data_resolution_test`、`dcp_platform_job_registry_test`、
`dcp_platform_job_result_store_test`、`dcp_platform_job_task_coordinator_test`、`dcp_platform_job_task_tree_test`、
`dcp_plugin_compute_runtime_test`、`dcp_plugin_runtime_test`、`dcp_plugin_workflow_runtime_test`、`dcp_plugin_runtime_rpc_test`。
CTest 参数为 `--test-dir build/asan --output-on-failure --parallel 2 -R '^(上述目标名的精确或表达式)$'`；
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`、`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，
LSan 仅使用既有 `test/sanitizers/BrpcLeak.supp`，没有新增抑制。

回归覆盖引用误传发布入口、schema/长度转换拒绝、候选 schema/回执补齐、非法失败码及互斥执行事实，
以及发布失败回滚、相同对象多租约、发布权退出后的任务取消、根归属隔离、后台清理阻塞时的逻辑期限、
取消/到期/Close 后既有借用存活，最后借用退出才归还真实容量。通知尾部仍占用原排队字节及会话信用。

初轮迁移编译及分支处理漏项、测试屏障临时对象析构阻塞等记录保留，不计为通过。
并行配置测试曾竞争临时端口：Model 探针读取了另一测试的 test.blocked 实例，随后 Model 绑定失败；
独立复验通过，最终网络测试按配置分开执行。端口预留机制属于测试设施的后续改进范围。
最终串行批次另暴露 future 就绪早于通知尾部退出的测试竞争；快照断言已移至现有资源归还等待之后，
不改变生产生命周期，修正后重复及最终消费者选择均通过。

未执行全仓全部测试、TSan、aarch64 实机、安装包或生产部署；未测量索引性能或进程 RSS。
索引分配异常回滚经源码路径核对，未注入 bad_alloc；发布/容量失败回滚及资源尾部已实际回归。
本节为提交前验证记录；用户数据与原离线缓存保留，未推送、部署或发布。

## 2026-10-10：taskId、任务树与 RPC v5

删除公共 TaskScope 和独立 scopeId，TaskTree 独占 list 节点并以迭代器维护父子关系；
按 taskId 贯通准入、绑定、子取消、数据归属和退出跟踪。Platform、插件及探针同步使用 RPC v5，
不兼容旧 v4 进程；HTTP v3、声学 protobuf v1、算法 ABI 和数据库 Schema 保持。

本轮日志位于 `build/verification/task-id-v5/`；以下为提交前验证结果，未部署或发布。

| 实际检查 | 结果及日志 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 正式程序及探针成功；debug-build.log、release-build.log |
| `./scripts/run_tests.sh debug -- --parallel 1` | 106/106，264.60 秒；debug-final-tests.log |
| `./scripts/run_tests.sh release -- --parallel 1` | 106/106，142.88 秒；release-final-tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`、build/release | 生产禁链、真实头闭包及独立消费者；debug-final-dependencies.log、release-final-dependencies.log |
| `./scripts/verify.sh format <98 个改动手写文件>` | 通过；format.log、format-files.txt |
| `./scripts/verify.sh tidy --mode debug <13 个关键单元>` | 无最终阻断；tidy.log、tidy-recheck.log、tidy-boundaries.log |
| 已有 ASan/UBSan 配置下的 12 个核心消费者 | 12/12，7.17 秒；asan-final-build.log、asan-tests.log |
| `git diff --check` | 通过 |

Sanitizer 选择式为：

```text
^dcp_(platform_(job_task_(tree|coordinator|rpc_support)|execution_(invocation_rpc|lifecycle)|node_task_rpc_binding)|plugin_(runtime|workflow_runtime|compute_runtime|host_lifecycle)|transport_execution_v5_codec|data_producer_store)_test$
```

ASan/UBSan 使用 address,undefined、detect_leaks=1、halt_on_error=1 和 strict_string_checks=1；
LSan 仅沿用 `test/sanitizers/BrpcLeak.supp`，没有新增抑制或重新插桩 Conan 共享依赖。
新增回归覆盖稳定迭代器、一次绑定、继承期限、子树取消及准入前取消、请求方实例失配不领取执行权，
以及其他插件不能修改已知任务状态。完整矩阵包含正式进程三拓扑、嵌套深度、DataRef 和安装组件。

初轮沙箱拒绝本机 socket，相关失败未计为通过；之后在允许本机监听的环境中完整复验。
首轮两配置各有五个失败目标：旧夹具仍返回 v4、生命周期夹具遗漏固定插件身份，以及版本替换误改
Schema v4 辅助函数。数据库迁移脚本与其测试已恢复原样，夹具修正后的完整矩阵均通过；
debug-all-tests.log、release-all-tests.log 保留失败证据。tidy 初轮三个 optional 访问阻断已修复后复验，
既有复杂度及拥有型参数提示未通过机械拆分或新增抑制消除。

未执行全仓 tidy、TSan、ARM 实机、多机器或性能测量；用户数据和离线归档保持。


## 2026-10-10 infra 职责拆分验收

用户确认的方案已实施：infra 只保留 config/log/identity/net，未恢复已删除的 json。
公共 C++ 值合同与独立公共线上合同位于 contracts；共同数据和通信分别位于 data、transport。
平台专用客户端、任务支持、生产者解析和统计聚合归 Platform；节点/控制任务服务由各自角色绑定。
所有任务通信仍使用唯一请求/取消/排空账本，线上协议与业务执行政策保持。

| 实际命令与范围 | 结果 | 证据 |
|---|---|---|
| ./scripts/build.sh debug；./scripts/build.sh release | 三个正式程序及探针均成功 | infra-split-final-debug-build.log、infra-split-release-build.log |
| ./scripts/run_tests.sh debug --xml -- --parallel 1 | 最终 106/106，264.15 秒；包含三组件隔离安装、Model 两种 ABI、科学回归和三拓扑 | infra-split-debug-verified-tests.log |
| ./scripts/run_tests.sh release --suite contracts --suite data --suite transport --suite platform --suite plugin_framework --suite acoustic --suite model --xml -- --parallel 3 | 88/88，21.33 秒 | infra-split-release-tests.log |
| 修正后的 Model/任务绑定消费者，两配置分别专项重跑 | 各 2/2；其他 Release 消费者未受测试夹具修正影响 | infra-split-consumer-recheck.log、infra-split-release-consumer-recheck.log |
| python3 scripts/ci/check-target-dependencies.py --build-dir build/debug；build/release | 两配置生产图、文件职责、真实头闭包、独立值消费者与动态依赖通过 | infra-split-debug-dependencies.log、infra-split-release-dependencies.log |
| python3 test/scripts/test_target_dependencies.py；test_proto_generation.py；test_run_tests_suites.py --source-dir . --build-dir build/debug | 32/32、3/3、11/11；最终 CTest 再次覆盖 | 实际工具输出及完整 Debug 日志 |
| ./scripts/verify.sh format 本轮文件 | 77 个不同手写文件通过，末次两测试修正复验通过 | infra-split-format-paths.txt、infra-split-format.log、infra-split-test-format-recheck.log |
| ./scripts/verify.sh tidy --mode debug 所选生产与测试单元 | 12 个不同编译单元通过；两测试最终修正复验通过 | infra-split-tidy.log、infra-split-test-tidy-recheck.log |
| 起点 c7c5a78b 与当前 Proto descriptor_set 对照 | 57 个消息/枚举/服务定义逐字节相同，排除源文件归属 | infra-split-wire-check.py、infra-split-wire-before/before.pb、infra-split-wire-after.pb |

以上日志位于 build/。原失败记录保留：首次 Debug 为 104/106，打包期间文档更新造成共享资产摘要不一致；
冻结文档后的第二次为 105/106，安装已通过，但 Model 测试夹具将 ReserveFailure::kUnavailable 误映射为 NotFound。
完成通知可早于通信尾部释放预留，夹具现按明确预留结果分类，不改变生产容量政策。新增异步测试的 promise
由完成闭包共享保活，失败路径也不借用已返回的测试栈。第三次为 105/106，Model 已通过，但多节点脚本的
未知模型监听探测断言失败；隔离复验 1/1 通过。最终采用串行全量，完整失败日志保留为
infra-split-debug-tests.log、infra-split-debug-final-tests.log、infra-split-debug-complete-tests.log。
最终全量及两配置相关消费者全部复验通过。

静态分析仍有既有冗余初始化、按值参数和复杂度提示，以及 GTest 宏展开的提示；没有阻断诊断或新增抑制。
本轮未执行全仓 tidy、Sanitizer、ARM 实机、多机器、容器重建或部署/发布。已执行本机正式安装消费者。
本轮按用户后续指令提交；用户数据与离线归档保持。


## 2026-10-10：任务 RPC 接口收敛

TaskInvocationRpcSupport 由每次接收固定配置和匿名校验函数的自由函数，改为构造时绑定实例身份、
输入限额及具名业务端口的协议适配对象。InvokeChild/AuthorizeExecution 仅接收四个标准 RPC 参数。
本机父作用域复核与执行授权分开命名；授权保留业务服务缩短的期限，异步回复独立持有请求关联和完成权。
两处 Platform 调用者同步迁移，公开头文件依赖按传输目标传播，contracts 未增加传输依赖。
线协议和现有业务拒绝顺序保持不变；必需业务端口缺失时在构造阶段拒绝。

日志为 `build/task-rpc-support-*.log`。

| 实际检查 | 结果及日志 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 正式程序成功；`debug-build.log`、`release-build.log`。Debug 最后两处绑定整理及公开依赖由下行最终消费者增量构建覆盖 |
| `./scripts/run_tests.sh debug --regex '<下列 Debug 选择式>' -- --parallel 3` | 最终 10/10，2.61 秒；`debug-tests-final.log` |
| `./scripts/run_tests.sh release --regex '<下列 Release 选择式>' -- --parallel 3` | 7/7，1.39 秒；`release-tests.log` |
| `./scripts/verify.sh format <本次七个手写 C++ 文件>` | 通过；`format.log` |
| `./scripts/verify.sh tidy --mode debug <本次四个编译单元>`，最后两处绑定复验 | 无阻断；`tidy.log`、`tidy-final.log`。既有头文件冗余初始化及测试拥有型回调参数提示保留 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产禁链、实际头依赖、独立消费者及动态库检查通过；`dependencies.log` |
| 已有 ASan/UBSan 配置专项目标构建与 CTest | 2/2，0.48 秒；`asan-build.log`、`asan-tests.log` |
| `git diff --check` | 通过 |

上表日志文件名均加 `task-rpc-support-` 前缀。Debug 最终选择式：

```text
^dcp_(infra_(task_invocation_(client|rpc_support)|execution_v4_codec)|platform_(execution_(invocation_rpc|outcome_flow)|job_task_coordinator|application_combined_lifecycle|m1_(same_instance|remote)|cancellation_remote))_test$
```

Release 选择式：

```text
^dcp_(infra_(task_invocation_(client|rpc_support)|execution_v4_codec)|platform_(execution_(invocation_rpc|outcome_flow)|job_task_coordinator|application_combined_lifecycle))_test$
```

新增七个协议边界用例覆盖必需端口缺失、授权期限和输入长度、非法元数据不进入业务端口、
授权拒绝及异常的一次完成、适配对象和请求析构后的延迟回复，以及父作用域拒绝不派发。
既有消费者覆盖内联完成后再次回调/抛异常、scope 一次授权、取消后的迟到完成和真实进程间派发。

ASan 使用 `cmake --build build/asan --parallel 3 --target dcp_infra_task_invocation_rpc_support_test
dcp_platform_execution_invocation_rpc_test`，随后 `ctest --test-dir build/asan --output-on-failure
-R '^dcp_(infra_task_invocation_rpc_support|platform_execution_invocation_rpc)_test$'`。
保持 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，仅沿用 `test/sanitizers/BrpcLeak.supp`。
未重跑全量 CTest、全仓 tidy、TSan、安装包、aarch64 实机或性能测试；本节为提交前验证结果，未部署或发布。

## 2026-10-09：成组赋值与局部代码结构收敛

本节验证上一轮胶水整改后的局部修正：整体赋值/移动、准备结果原地补齐、去掉实参内长 lambda，
收缩枚举转换样板，以及回复辅助类型和测试命名空间的职责范围。仅修改现有文件，未引入新抽象层。
下节全量结果属于先前冻结版本，本次结果由以下受影响实现与消费者验证组成。
日志目录：`build/verification/concise-review-20261009/`。

| 实际检查 | 结果及日志 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 正式程序成功；`debug-build.log`、`release-build.log` |
| `./scripts/run_tests.sh <debug或release> --regex '<下列选择式>' -- --parallel 3` | 各 22/22；`debug-tests.log`（80.90 秒）、`release-tests.log`（2.36 秒） |
| 最后 optional 直接返回与声明参数名对齐的 Debug 消费者复验 | 4/4；`debug-tail-recheck.log`，仅复验 contract/preparation/preparation_integration/workflow |
| `./scripts/verify.sh format <本次19个手写文件>` | 通过；`format.log` |
| `./scripts/verify.sh tidy --mode debug <本次16个编译单元>` | 无阻断；`contracts-infra-tidy.log`、`modules-tidy.log`、`modules-tidy-final.log`、`platform-tidy.log`、`plugins-tidy.log` |
| 已有 ASan 配置专项目标构建和 CTest | 10/10；`asan-build.log`、`asan-tests.log`，覆盖赋值/移动及生命周期风险 |
| 两配置 `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 通过；`debug-dependencies.log`、`release-dependencies.log` |
| `git diff --check` | 通过 |

22 个目标的实际选择式：

```text
^dcp_(contracts_plugin_descriptor|infra_(task_invocation_client|execution_v4_codec)|platform_(job_(executor|service)|execution_plugin_release_catalog|execution_invocation_rpc|application_combined_lifecycle)|plugin_(runtime|compute_runtime|runtime_rpc|workflow_runtime)|model_executor|acoustic_(contract|solver|preparation(_integration)?|section_codec|workflow|calculation_(same_instance|separate_operations|remote)))_test$
```

科学 solver 仍实际执行原 18 组参考的 1/2/4/8 线程矩阵，未删除用例或改变夹具。新增消费者验证
整体清空的捕获释放顺序、关闭存储时内联阈值的完整成功结果，以及装配错误不交付半成品。
ASan 使用 `cmake --build build/asan --parallel 4 --target <所选10目标>` 后运行 CTest；实际选择式为
`^dcp_(infra_task_invocation_client|platform_(job_executor|execution_plugin_release_catalog)|plugin_(runtime|compute_runtime|runtime_rpc)|acoustic_(preparation|workflow|section_codec)|model_executor)_test$`。
保持 detect_leaks/halt_on_error/strict_string_checks，UBSan halt_on_error/print_stacktrace；仅沿用
`test/sanitizers/BrpcLeak.supp`，共享 Conan 依赖未重新插桩。
静态提示级复杂度、必要拥有参数和原核初始化仍保留，没有为减少提示机械拆函数。

本次未重跑全量 CTest/tidy、安装包、TSan、aarch64 实机、多机器或性能测量；未沿用旧结果冒称本次通过。
工作区改动尚未提交，用户数据和离线缓存保持原状。

## 2026-10-09：全模块胶水代码与值语义整改

本节对应 `b9dbfbf7` 后的当前工作区。逐模块检查覆盖 247 个生产手写 C++ 文件，具体整改与保留理由见
[审查记录](reviews/readability-2026-10-05.md#2026-10-09全模块胶水代码与值语义整改)。
日志目录为 `build/verification/glue-review-20261009/`。协议、数据库 Schema、插件算法 ABI、固定科学
及二进制夹具未改，不能用此前阶段结果替代本轮证据。

| 实际命令与选择 | 结果及日志 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 两配置正式程序均成功；`debug-build.log`、`release-build.log` |
| `./scripts/run_tests.sh debug --xml -- --parallel 3` 最终冻结回归 | 105/105，200.20 秒；`debug-final-tests.log` |
| `./scripts/run_tests.sh release --xml -- --parallel 3` 最终回归 | 105/105，105.77 秒；`release-final-tests.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 生产图、实际头依赖和独立消费者通过；`debug-dependencies.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 同样覆盖最终消费者并通过；`release-dependencies.log` |
| `cmake --build build/debug --parallel 3 --target dcp_route_index_benchmark dcp_platform_node_route_index_benchmark` | 两个性能消费者编译通过；`benchmarks-build.log`，未进行性能测量 |
| 相同两目标的 Release 编译 | 通过；`release-benchmarks-build.log` |
| `./scripts/verify.sh format <改动手写 C++ 文件>` | 59 文件通过；`format.log`、`format-selection.json` |
| `./scripts/verify.sh tidy --mode debug <所选编译单元>` | 45 个不同单元检查及必要修复复验无阻断；见下文日志 |
| 已有 ASan 配置下的 21 个专项目标构建及 CTest | 21/21，3.45 秒；`asan-build.log`、`asan-tests.log`、`asan-selection.json` |
| `git diff --check` | 通过 |

Debug 首轮为 103/105（`debug-tests.log`），两个旧测试存在实际等待条件竞争：Compute 测试在首次停止
期限耗尽后仅等 running 容器清空便宣称尾部排空；投影测试把目录登记 ACK 当成 SQLite 后台提交完成。
前者现在等待真实 Returned 与排空，后者显式阻塞 SQLite 写入验证登记仍可成功，再等待完整投影行。
没有放宽生产停止期限或让权威目录等待运维数据库。修复后的插件专项 3/3，原竞争用例连续 50 次通过
（`plugin-repair-tests.log`）；投影完整目标连续 20 轮通过（`platform-projection-repeat.log`，12.51 秒）。
两修复完成后重新运行完整 Debug，首轮失败日志保留，没有将 103/105 冒称通过。

Release 初次测试构建在新增 Catalog 回归的 optional 内部 vector 访问处被 GCC 15 `-O3` 的
`maybe-uninitialized` 阻断，没有启动 CTest（`release-tests.log`）。测试改为具名策略值再赋入 optional，
保留冻结能力冲突断言，没有关闭 Werror。Debug/Release 该目标各 1/1 和定向静态检查通过
（`release-catalog-repair.log`），随后完整 Release 105/105。
该纯测试表达修正后的 ASan 单目标复验也通过（`asan-catalog-rebuild.log`、`asan-catalog-recheck.log`）；
其余已通过检查的实现没有后续行为变化，不重复执行。Debug 证据由完整矩阵及该受影响单目标复验共同组成。

静态分析分域选择：contracts/infra 10、Platform 17、plugins 9、modules 7 个单元；随后新增竞争测试
ComputeRuntimeTest 和 PlatformEndToEndTest 各 1，共 45 个不同单元。
日志为 `contracts-infra-tidy.log`、`platform-tidy.log`、`plugins-tidy.log`、`modules-tidy.log`。
插件初次有 6 处 optional 访问阻断，修复终态读取及两个测试的访问保护后，4 单元复验通过
（`plugins-tidy-repair.log`，包含新增 Compute 测试）。投影测试独立分析通过
（`platform-projection-tidy.log`）；FieldComposition 声明参数名与实现对齐后复验通过
（`modules-tidy-recheck.log`）。既有复杂度、拥有型参数、GTest 宏和原核初始化提示保留，未新增抑制。

ASan 直接使用 `cmake --build build/asan --parallel 4 --target <21 个目标>` 和
`ctest --test-dir build/asan --output-on-failure --parallel 3 -R <完整目标选择式>`。
实际目标和完整参数在 `asan-selection.json`；选择与当前 CTest 注册表逐项核对，未接受空或缺失选择。
环境保持 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，LSan 仅沿用
`test/sanitizers/BrpcLeak.supp`，没有新增抑制或重新插桩共享 Conan 依赖。

行为覆盖包括完整发布/操作/schema、实例列表顺序、旧节点和旧 scope 拒绝、迟到 Channel 驱逐、冻结登记
与实时计数分离、typed 失败诊断、Model 包销毁后的库/限额所有权、YAML 缺失/null/类型错误、声学来源
顺序和数量、1 ULP 差异/NaN/正负零、未启用阵元字段和未归一方位。完整测试包含 18 组冻结科学参考的
1/2/4/8 线程矩阵、独立 PCHIP、三拓扑及安装组件消费者。

本轮未运行全仓 tidy、TSan、aarch64 实机、多机器或性能测量。当前为本地工作区改动，尚未提交；
用户数据和三个离线缓存归档保持原状。本轮整改范围内没有剩余实现或阻断检查。

## 2026-10-09：准入、任务绑定、排空与声学准备简化

本轮以 `6adf0551` 为基点，保持 HTTP v3、RPC v4、插件 ABI、部署角色和科学公式不变。
准入改为完整操作或明确失败；根/子任务统一安装绑定；PluginRuntime/ComputeRuntime 共用内部排空租约；
声学准备对象统一管理文件身份和冻结预算，删除独立 AcousticDataSnapshot。
保留独立的准入、活动信用、执行状态与尾部事实，没有将它们合并为一个状态。

日志目录为 `build/verification/architecture-simplification/`，下表未另注明的日志均相对此目录。
此前章节与上一轮只读审查的结果不能代替本轮证据。

| 实际检查 | 本轮结果与证据 |
|---|---|
| `./scripts/build.sh debug` | 正式程序构建成功；`debug-build.log` |
| `./scripts/run_tests.sh debug --suite plugin_framework -- --parallel 2` | 9/9；原始会话工具输出，未另存日志 |
| `ctest --test-dir build/debug --output-on-failure -R dcp_platform_job_task_` | 配置环境中的 TaskTree/TaskCoordinator 专项 2/2；`task-tests.log` |
| `./scripts/run_tests.sh debug --suite acoustic --regex '^dcp_acoustic_(preparation(_integration)?\|data_catalog\|workflow)_test$'` | 4/4；`acoustic-focused.log` |
| 下列平台/声学集成选择 | 22/22；`integration.log`，包含 M1、嵌套、DataRef、取消及声学三拓扑 |
| 下列补充消费者选择 | 4/4；`consumers.log`，包含最终 Preparation 测试访问保护的复验 |
| `cmake --build build/debug --parallel 3 --target dcp_platform_node_route_index_benchmark` | 编译通过；`benchmark-build.log`，没有测量性能 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 实际生产链接/头依赖和独立消费者检查通过；`dependencies.log` |
| `python3 test/scripts/test_target_dependencies.py` | 31/31；`dependency-tests.log` |
| LLVM 18 改动文件格式 | 24 个手写 C++ 文件通过；`format.log`、`format-selection.json`，包含新建 RuntimeDrain |
| 15 个受影响编译单元定向 tidy | 无阻断；`node-tidy.log`、`task-tidy.log`、`acoustic-tidy.log`、`acoustic-tidy-recheck.log`及 `build/runtime-drain-tidy.log` |
| 下列 ASan/UBSan 资源与生命周期选择 | 9/9；`asan-build.log`、`asan-tests.log` |
| `git diff --check` | 通过 |

平台与声学集成、补充消费者的实际命令：

```bash
./scripts/run_tests.sh debug --regex '^dcp_(platform_(job_service|node_directory|api_.*|application_combined_lifecycle|execution_(lifecycle|instance_integration)|(m1|nested|data|cancellation)_(same_instance|cross_plugin|remote))|acoustic_calculation_(same_instance|separate_operations|remote))_test$' -- --parallel 3
./scripts/run_tests.sh debug --regex '^dcp_(acoustic_preparation|platform_(execution_instance|node_types|node_consumer))_test$' -- --parallel 3
```

第一条中的 `execution_instance_integration` 没有匹配项，正式实例集成目标 `execution_instance` 已在第二条
实际执行；两条命令都按非空选择分别统计。Debug 合计覆盖 40 个不同 CTest 目标，不是全量回归。

ASan 使用已有独立配置；因测试入口只提供 Debug/Release，专项目标直接使用 CMake/CTest：

```bash
cmake --build build/asan --parallel 4 --target \
  dcp_plugin_runtime_test dcp_plugin_compute_runtime_test dcp_plugin_workflow_runtime_test \
  dcp_plugin_host_lifecycle_test dcp_platform_job_task_coordinator_test \
  dcp_platform_node_directory_test dcp_platform_job_service_test \
  dcp_acoustic_workflow_test dcp_acoustic_preparation_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/asan --output-on-failure --parallel 3 \
  -R '^dcp_(plugin_(runtime|compute_runtime|workflow_runtime|host_lifecycle)|platform_(job_task_coordinator|node_directory|job_service)|acoustic_(workflow|preparation))_test$'
```

新增行为验证涵盖：禁用操作与合同缺失的区分、满槽不影响合同查询、根/子两种退出顺序下的信用和预留、
最终退出报告及完成捕获阻塞时不能提前排空、超时后迟到退出、文件变化后的方位准备和异步结果消费、
全部子任务完成及最终编码后的身份变化。声学容量公式、真实 capacity 检查与初始预算稳定性保留。

静态检查仍有既有复杂度、拥有型参数、冗余初始化和测试宏提示，未新增抑制或关闭告警。
本轮未运行 Release、全量回归、TSan、aarch64 实机或多机器测试；共享 Conan 依赖未重新插桩。
上一轮审查的 ACK 重复确认、旧实例临时文件、能力聚合和两个输入数值边界问题不在本轮简化范围。
以上为本轮提交前的验证记录；用户数据与离线缓存保持原状。

## 2026-10-09：公共合同与协议边界整改完成验证

本节对应 contracts、infra/protocol、声学领域 protocol，以及 Platform 六个业务目录的当前工作区。
此前较早章节的结果只属于各自阶段，不能代替本次证据。保留全部已有改动、用户数据与离线缓存。

| 实际检查 | 本次结果与日志（build/） |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 四个正式程序均成功；contract-protocol-stage2-build.log、contract-protocol-release-build.log |
| 迁移后的公共合同/基础能力 | 12/12；contract-protocol-stage1-tests.log |
| 行为与生命周期消费者专项 | 18/18；contract-protocol-stage2-tests.log |
| `./scripts/run_tests.sh debug --xml -- --parallel 3` | 105/105，198.02 秒；contract-protocol-debug-final-tests.log |
| `./scripts/run_tests.sh release --xml -- --parallel 3` | 105/105，105.49 秒；contract-protocol-release-tests.log |
| `python3 test/scripts/test_target_dependencies.py` | 31/31；contract-protocol-guard-tests.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/<debug或release>` | 两配置生产图、头依赖、核心/独立消费者全部通过；contract-protocol-debug-final-guard.log、contract-protocol-release-guard.log |
| `./scripts/verify.sh format --all` | 通过，仅格式化只读检查确认的本轮文件；contract-protocol-format.log |
| `./scripts/verify.sh tidy --mode debug <15 个受影响编译单元>` | 通过，无阻断诊断；contract-protocol-tidy.log |
| ASan/UBSan 核心及 M1/嵌套三拓扑 | 16/16，18.64 秒；contract-protocol-asan-tests.log |
| ASan/UBSan DataRef/取消三拓扑 | 6/6，33.69 秒；contract-protocol-asan-data-cancel.log |
| 10 个迁移 Proto 与 HEAD 内容逐字节比较 | 完全相同；只改变来源目录和生成配置，生成头/版本/安装合同保持 |
| 三组件打包与安装消费者 | 两配置完整回归均实际执行；声学三拓扑、Model 两种 ABI、配置/数据保留及卸载合同通过 |
| `git diff --check` | 通过 |

新增 TaskInvocationClient 回归分别覆盖本机任务入口和控制端：关闭业务后仍能报告/取消、
报告和取消真实阻塞时排空失败，以及最终关闭后拒绝新通信。共同结果规则验证 schema/回执与实例失配；
编码失败保留业务成功，不重新生成失败终态。原有内联、异步、超时、scope 重送、来源撤销和尾部回归保留。

首次 Debug 完整回归为 102/105，三个旧测试服务器仍把候选结果直接编码，触发完整值校验并中止。
它们现在在自身业务提供者中准备完整值；协议损坏仍在编码后注入，故障覆盖保留。
三个失败项独立复验 3/3（contract-protocol-fixture-repair.log），随后完整 Debug/Release 均重新通过。
首次失败日志 contract-protocol-debug-tests.log 保留，不能冒称该次执行成功。

ASan 保持 detect_leaks=1、halt_on_error=1、strict_string_checks=1；UBSan 保持 halt_on_error=1、print_stacktrace=1，
LSan 仅使用既有 test/sanitizers/BrpcLeak.supp，没有新增抑制。配置来自已有 build/asan，共享 Conan 依赖未重新插桩。
静态提示涉及既有复杂度、必要的拥有型参数和测试旧命名/复制；已复核，不为消除提示拆分职责或关闭告警。

本次为 x86_64 WSL；未新增 aarch64 实机、多机器、TSan 或性能测量。未运行新的单次 verify full，
实际执行完整两配置回归、全量格式、两配置依赖以及所选静态/内存检查。验证完成时尚未提交。

用户随后要求分阶段提交：实现/对应测试/构建为 `e720bf95`，现行规范与架构为 `5ea1fd3f`，
验证及实施记录单独作为第三阶段。提交前仅修正四个新 CMake 文件末尾空行，Debug 配置构建退出 0且无需重编译；
暂存差异检查通过，文档/测试选择器合同复验 1/1。全部提交仅在本地；未推送、部署或发布，用户数据与离线缓存未纳入。

## 2026-10-09：全仓模块与职责整改完成验证

本节对应当前 platform/plugins/modules/infra 源码与目标布局；后续较早章节仅属于各自历史快照。
生产文件由 cmake/DcpModules.cmake 唯一声明，44 个目标覆盖全部手写源文件及公开/私有头。
没有修改 Proto 定义、Model ABI、数据库 Schema 或科学内核代码；正式程序开发产物统一到 build/<mode>/bin。

| 实际命令与范围 | 最终结果与本机证据 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 退出 0；full-module-close-build.log、full-module-final-release-build.log |
| `./scripts/run_tests.sh debug --xml` | 104/104，266.29 秒；full-module-final-debug-complete.log |
| `./scripts/run_tests.sh release --xml` | 104/104，141.78 秒；full-module-final-release.log |
| `python3 test/scripts/test_target_dependencies.py` | 31/31；覆盖未分类新文件、缺失实际对象/头闭包及跨模块禁链 |
| 两配置 `check-target-dependencies.py --build-dir build/<mode>` | 退出 0；full-module-final-guard-debug.log、full-module-final-guard-release.log |
| `./scripts/verify.sh format --all` | 退出 0；full-module-final-format.log |
| 完整 181 个编译单元静态检查及修复复验 | full 首轮完成全部选择，5 处 optional 阻断已修复；4 个受影响单元及最后实例政策/性能单元复验退出 0；full-module-full.log、full-module-final-tidy.log、full-module-instance-tidy.log、full-module-performance-tidy.log |
| ASan/UBSan 生产链选择 | 30/30，54.76 秒；数据、Job/Task、插件及 M1/DataRef/取消/嵌套/声学三拓扑；full-module-asan-tests.log |
| 最后输出/实例政策修复的 ASan/UBSan 复验 | 6/6，4.29 秒；Compute/Workflow/统一入口/RPC/宿主/实例集成；full-module-asan-final-tests.log |
| Release 两个路由性能消费者构建 | 退出 0；full-module-performance-build.log；只验证构建，不产生性能测量结论 |
| 三组件安装消费者 | 纳入两配置完整测试，覆盖声学三拓扑、Model 两种 ABI、配置/数据保留和定向卸载 |
| `git diff --check` | 退出 0 |

日志均在 build/。XML 仅来自 GTest；脚本和 system 测试实际执行并计入 104 项，未冒称它们有 GTest XML。
ASan 保持 detect_leaks=1、halt_on_error=1；只沿用既有 BrpcLeak.supp，没有新增或扩大抑制。

`./scripts/verify.sh full` 的原始单次退出码为 1：两模式全量、格式与依赖已通过，末尾静态出现 5 处阻断。
修复后只复验受影响编译单元；最后输出身份校验调整完成两模式 104 项及相应内存/静态复验，
不能把原始 full 单次日志改写成退出 0。提示级复杂度、必要拥有型参数和外部 ABI 命名诊断已复核，
保留职责完整性，没有全局关闭 -Werror 或按指标机械拆分对象。

本轮为 x86_64 WSL；未新增 TSan、aarch64 实机、多机器或性能结论，共享 Conan 依赖未重新插桩。
用户数据及离线缓存保留；没有提交、部署或发布。任务范围内没有剩余迁移或阻断检查。

## 2026-10-09：模块职责归位（当前工作区）

本节验证当前工作区中的 Job/Task/Data 职责迁移、启动装配与回滚保活、模块依赖守卫。
本轮修改按用户要求本地提交，其证据独立记录在[模块职责审查](reviews/module-ownership-2026-10-08.md)，
下节独立快照的通过结果不能替代本节验证。既有修改、数据和离线缓存保留。

| 实际检查 | 本轮结果 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 退出 0；对应消费者通过测试入口增量构建 |
| `./scripts/run_tests.sh debug --xml -- --parallel 3` | 102/102；含声学科学参考、安装包及真实进程链 |
| `./scripts/run_tests.sh release --xml -- --parallel 3` | 102/102；同样覆盖完整安装与业务链 |
| 最后测试 optional 缺失分支修正 | Debug/Release 各单独复验任务协调目标 1/1 |
| `python3 test/scripts/test_target_dependencies.py` | 29/29；直接/传递禁链、上游打包边界、未编译头、实际头闭包与缺失对象失败 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/<debug或release>` | 两配置退出 0，包含新增 runtime 实际头闭包 |
| 本轮 27 个手写文件 LLVM 18 format | 通过；最后单文件格式复验通过 |
| 所选 12 个编译单元 Debug tidy | 两条测试 optional 阻断已修复，该单元复验退出 0；其余未变单元无阻断，提示级诊断另记 |
| ASan/UBSan 所有权与生产链专项 | 21/21，27.47 秒；数据租约/Job/Task/App/插件运行时及 M1、数据、取消、嵌套、声学三拓扑 |
| `git diff --check` | 退出 0 |

ASan 构建与测试使用现有独立 build/asan。测试保持 `detect_leaks=1`、`halt_on_error=1`，
只沿用既有 BrpcLeak.supp；日志为 build/verification/module-ownership/asan.log。
全量中既有插件测试的通知/实际会话释放时序问题已按 RuntimeAdmission 的所有权事实修正，未削弱生产合同。
本轮不含新的 TSan、aarch64 实机、多机器或性能结论；共享依赖未重新插桩。

## 2026-10-09：架构收口最终验收

验收源码为独立快照`81f37ddacc3b54da9c08d90a27bd55faf53ba073`，源码摘要
`a4a67848ad5192866c9f75e7845e54db31aedc1ff45c11dc40ea510bae01bdd1`；路径清单在
`build/verification/consolidation/snapshot-source-final.json`。另一路未提交的模块归属改动未纳入此结论，
保持在原工作区；不能把本结论用于该批改动后的任意工作区快照。ARM仿真仍停止，ARM真机、多机器、
systemd实际激活及未插桩brpc/bthread同步不在本次覆盖内。

| 实际检查 | 结果 | 本机证据（build/verification/consolidation） |
|---|---|---|
| 全范围检查及修复复验 | Debug/Release各101/101、格式与两配置依赖通过；full末尾4处测试静态阻断已修复，对应tidy和两模式/ASan目标复验退出0 | snapshot-isolated-full-final.log、snapshot-repair-*.log |
| 科学回归 | 原18组×1/2/4/8线程、0.01 dB；插值/PCHIP/相干阵列0.0001 dB通过，未重录参考 | 同一full日志中的acoustic目标 |
| ASan/UBSan | 27/27，57.60秒；真实RPC/嵌套/取消/DataRef/声学及新增生命周期消费者 | snapshot-asan-final-tests.log |
| TSan NodeSession同步 | 独立std同步2/2，halt_on_error=1，无抑制 | snapshot-tsan-final-tests.log |
| 最终Release三包安装消费 | 退出0；三拓扑Single/ACT/MIX、Model两ABI、配置/数据保留及定向卸载 | snapshot-final-installed-consumer.log |
| 当前源码镜像 | 两个正式Dockerfile构建及声学三拓扑/失败/SIGTERM退出0 | docker-platform-build.log、docker-plugin-build.log、docker-三拓扑.log |
| 三包摘要/旧产物核对 | SHA与sidecar一致，正式清单无旧程序、SDK及旧RPC v3 | snapshot-packages.json |

全范围检查基于1f98e85；其后唯一受验代码变化为81f37dd中的测试optional检查，已完成相关复验。准确命令、选择范围、退出码和耗时在snapshot-commands.jsonl。Full选择的101项来自重新配置后的
实际清单；本次full未请求GTest XML，依据CTest完整执行和日志，不冒称已生成XML。
共享四份只读科学数据及既有离线依赖，构建/安装临时目录独立；没有部署、发布或删除用户资产。
最初原工作区full/ASan因并行编辑接口不完整失败，独立快照首次因Conan版本声明未入库失败；
这些失败日志保留，不计为通过。源码闭包修复后固定快照执行全范围；最后4处新增测试optional静态阻断在81f37dd修复，受影响目标复验通过。full单次命令退出1保留，不冒称退出0；未受影响的已通过项不重复。

## 4.0迁移快照的既有验收记录

> 4.0迁移快照验收（2026-10-08）：实现、三组件安装链及x86_64完整质量已通过；ARM仿真已按用户要求停止，留待真实环境。
> 以下历史章节不作为本轮最终完成证据；本轮命令与日志见本节及实施记录。

业务代码基点f03c0e8，随后修复性能消费者旧字段和缓存摘要可搬运性；用户文档清理提交a194f09不改变受验代码。
源码摘要为331339118bdaf1ccf06d6155d9349cf5c1cdd8a3028c3d7bcbeb669bfc5f5316，
选择范围保存在build/verification/stage8-source.json。普通检查均在x86_64 WSL运行。

| 实际检查 | 结果 | 证据 |
|---|---|---|
| build.sh debug、run_tests.sh debug --xml | 退出0，100/100 | stage8-final-01/02.log |
| build.sh release、run_tests.sh release --xml | 退出0，100/100 | stage8-final-03/04.log |
| 两配置check-target-dependencies | 均退出0 | stage8-final-05/06.log |
| Release platform/acoustic/model包 | 均退出0 | stage8-final-07/08/09.log |
| 当前Release包安装消费者 | 退出0，三拓扑Single/ACT/MIX与Model两ABI | stage8-final-10.log |
| 审查修复后ASan/UBSan | 23/23，51.87秒 | stage8-asan-tests.log |
| TSan可观测子集 | 4/4 | stage8-tsan-supported.log |
| 全仓verify.sh full | 初轮性能工具旧字段阻断已修复，最终退出0 | stage8-full.log、stage8-final-full.log |
| 缓存脚本受影响复验 | Debug/Release正式测试入口各1/1，内含10项脚本用例 | stage8-cache-debug.log、stage8-cache-release.log |
| aarch64目标/依赖闭包 | 用户要求停止仿真，真实环境待验；未产生七目标通过证据 | stage8-arm-qemu-current.log |

上述日志位于build/verification。两个测试入口真实选择100项，脚本/system测试没有GTest XML
时仍执行并记入CTest总数；科学检查使用原冻结参考，不重录。

TSan不覆盖未插桩brpc/bthread的同步与栈切换；Workflow/TaskCoordinator尝试日志仍保留，
不能计为通过。JobResultStore低FD用例需多线程fork，TSan明确不支持，普通及ASan仍覆盖。
多机器和ARM实机未覆盖；aarch64仿真构建不替代ARM实机科学/性能验收。

验证范围由改动影响决定。构建与测试复用 `scripts/build.sh`、`scripts/run_tests.sh`；
`scripts/verify.sh` 统一格式和静态检查，并提供组合入口。所有命令在 Linux/WSL 中执行。

## 工具与规则来源

- C++17；CMake/Ninja/Conan 依赖流程沿用现有项目配置。
- 格式和静态分析固定使用 **LLVM 18**，优先选择 `clang-format-18` / `clang-tidy-18`。
  若仅有无版本后缀的命令，也必须是 18。可用 `CLANG_FORMAT`、`CLANG_TIDY` 指定同版本可执行文件。
- `.editorconfig` 统一 UTF-8、LF、文件末尾换行和缩进；
  `.clang-format` 定义 C++ 排版，`.clang-tidy` 定义正确性、命名和可读性检查。
- 配置语义参考 [clang-format 18 官方说明](https://releases.llvm.org/18.1.8/tools/clang/docs/ClangFormatStyleOptions.html)
  和 [clang-tidy 命名选项](https://releases.llvm.org/18.1.8/tools/clang/tools/extra/docs/clang-tidy/checks/readability/identifier-naming.html)。
  升级工具须同时评估配置、CI 和检查器测试，不能只替换本地默认命令。

格式顺序为对应头、标准库、第三方/系统头、项目头。
无路径第三方头（如 httplib.h、sqlite3.h）及 POSIX 头在配置中单独分类；
新增这类头时同步维护分类并验证，不把所有尖括号头都归入标准库。

## 命令与验证范围

```bash
# 只检查显式文件格式；不修改文件
./scripts/verify.sh format src/platform/common/Net/Endpoint.cpp src/platform/common/Net/Endpoint.h

# 静态分析：必须已有对应编译数据库和生成头
./scripts/build.sh debug
./scripts/verify.sh tidy --mode debug src/platform/common/Net/Endpoint.cpp

# 日常改动：增量构建生产目标、编译并执行选定测试、检查指定文件
./scripts/verify.sh quick --suite common --regex endpoint -- \
  src/platform/common/Net/Endpoint.cpp src/platform/common/Net/Endpoint.h

# 纯脚本/配置修改可省略 C++ 文件列表
./scripts/verify.sh quick --suite scripts --regex verify

# 显式全量格式或静态分析
./scripts/verify.sh format --all
./scripts/verify.sh tidy --all --mode debug

# 合并/发布检查：全部格式、Debug/Release 构建测试、架构依赖检查、Debug tidy
./scripts/verify.sh full
```

无参数或非法参数返回失败，不启动全量验证。文件路径相对于调用目录。
`--all` 选择 Git 跟踪和未被忽略的新 `src/`、`test/`、`plugins/`、`include/`、`examples/` 手写 C++，
跳过已经删除的路径。生成的 `.pb.h/.pb.cc`、build、Conan 缓存和外部源码不参与。

`tidy` 拒绝头文件作为独立输入，也拒绝不在编译数据库中的源文件，避免缺失参数时静默退化。
头文件变更须明确列出受影响编译单元；quick 只能防止“只给头文件”，无法自动证明调用者覆盖完整。
改变 CMake、编译选项或 Proto 后先构建，确保数据库与生成头为当前状态。
GCC 构建由检查入口读取 CMakeCache 中的实际编译器，显式选择其标准库路径；仅在静态分析中忽略
Clang 不识别的 GCC 告警选项（如 `-Wno-aligned-new`），实际构建仍保持 `-Werror`。
可选的 `DCP_ENABLE_CLANG_TIDY=ON` 使用相同版本和兼容参数，生成 Proto 目标不执行手写代码检查。
`--all` 遇到尚未配置的可选插件会明确失败，应先在构建中启用它，不跳过后声称全量通过。

quick 的多个 suite 取并集，regex 再取交集，测试选择规则完全沿用 run_tests.sh；
空匹配和失败退出会向上传递。quick 不做全部依赖隔离检查或 Sanitizer，不能代替 full。
full 首个失败即停止，之后的检查没有执行；它也不包含真实部署、性能验收和 Sanitizer。

## 按改动选择验证

| 改动 | 最小验证 | 何时扩大 |
|---|---|---|
| 文档、注释 | 内容/链接、`git diff --check`；C++ 注释另查格式 | 修改命令时实际验证入口 |
| C++ 实现 | 改动文件格式、受影响编译单元 tidy、构建和相关测试 | 行为变化补边界/失败回归 |
| 头文件、公开接口 | 上述检查与调用者编译/测试 | 跨模块接口增加消费者和集成测试 |
| RPC、路由、状态、容量、生命周期 | 对应单元与集成测试 | 执行链变化覆盖 HTTP/Standalone 系统测试 |
| CMake、依赖、Proto | 构建、相关测试、核心依赖隔离检查 | 合并/发布执行 Debug/Release 全量 |
| 验证脚本、格式/tidy 配置 | 脚本合同测试、真实工具配置/规则探针 | 验证 CI 使用相同工具和入口 |
| 内存、借用、并发 | 相关用例和有针对性的 Sanitizer | 不默认重跑全部配置 |

基础命令：

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --suite master
./scripts/run_tests.sh debug --suite worker --regex task
./scripts/run_tests.sh debug --list --suite system
./scripts/run_tests.sh debug --suite scripts --regex verify
./scripts/run_tests.sh debug --xml

# 完整运行当前注册的测试，包含测试程序和夹具的增量编译
./scripts/run_tests.sh debug
./scripts/run_tests.sh release

# 依赖门禁需要已构建的核心测试，完整测试入口会构建它们
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
git diff --check
```

## 诊断处理与历史迁移

- 编译诊断、分析器和选定的高风险检查属于错误级，具体列表以 `WarningsAsErrors` 为准。
  命名、性能建议、认知复杂度和函数大小先作为提示，必须评估其含义，不能仅看退出码。
- 复杂度 45、语句数 100、参数数 5 是审查提示，不是强制拆分指标。
  不为消除诊断添加无意义包装、运行时断言或提高阈值。
- 确认误报时仅在最窄位置使用带检查名的 `NOLINT/NOLINTNEXTLINE` 并附中文理由；
  不在整个目录关闭规则。第三方接口命名和生成代码按其合同处理。
- 日常规则调整不隐含全仓重排或业务重构；只有明确授权的专项才扩大范围。
  本次 P0—P7 代码整改已获全仓授权；下方历史记录保留当时的范围和结论，不代表当前状态。
- CI 保留全量格式检查，并固定与本地相同的版本和入口；Debug 构建、测试完成后执行全量 tidy。
  历史格式问题仍会令门禁失败，不通过隐藏文件、扩大豁免或降低错误级掩盖。
- 交付报告写明实际命令、模式、测试范围、失败与未验证项。
  已有记录不能代替本次结果；未受后续改动影响的检查不重复执行。

## 2026-10-05 全项目剩余问题整改验证

本轮以 `cd012d24c3223d891ed22aa1ffc6682af138faf8` 为起点，覆盖原核对清单剩余 38 项；逐项实现、合同、兼容性与阶段证据见 [整改计划](remediation/project-remediation-2026-10.md)。下面更早日期的记录是历史证据，不代表本轮结果。

环境：WSL Ubuntu 26.04 / Linux x86_64 / GCC 15.2.0 / CMake 4.2.3 / Ninja 1.13.2 / LLVM 18.1.8 / Conan 2.29.1。源码与实际选择范围保存在 `build/verification/project-remediation-20261004/` 的 `final-implementation-sources.json`、`s7-selection.json`。

| 检查 | 实际命令及证据 | 结果与边界 |
|---|---|---|
| Debug 全量 | `./scripts/verify.sh full` 的正式构建和 `./scripts/run_tests.sh debug`；`s7-full.log` | 77/77，328.41 秒；五组件重新打包/组合安装、HTTP/四进程/Standalone/SDK 消费均通过；最后六文件调整后受影响 9/9 再验收 |
| Release 全量 | 同一 full 入口的正式构建和 `./scripts/run_tests.sh release`；`s7-full.log` | 77/77，158.55 秒；包含五组件重新打包和安装消费，没有复用旧包；最后六文件调整后受影响 9/9 再验收 |
| 全仓格式及静态分析 | 同一 full 入口，LLVM 18；`s7-full.log`、`s7-selection.json` | 266 个手写文件格式通过；147 个选定编译单元已完成：稳定输入全量记录 + 六文件/PCHIP 定向修复重验；最终 266 文件格式通过，包含新消费者 |
| 架构依赖隔离 | full 内 `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 与 `build/release` | 两模式生产禁链、纯核心源码/实际头依赖、独立测试链接及动态库检查通过 |
| ASan/UBSan/LSan | 下述命令；`s7-asan-build.log`、`s7-asan.log` | 12/12，251.96 秒；最后调度引用调整后 ASan 再验 1/1，s7-asan-repair.log；泄漏检查开启，仅沿用 `BrpcLeak.supp` 的单一上游抑制，没有新增抑制 |
| TSan | 下述命令；`s7-tsan-build.log`、`s7-tsan.log` | 4/4，2.90 秒；覆盖环境并发、PluginRuntime 通知及纯核心状态，不代表整个 brpc/bthread 链已被检查 |
| 当前容器交付 | 两个正式 Dockerfile 使用独立 `dcp-remediation:s7-*` 标签；`s7-docker-standalone-final.log`、`s7-docker-plugin-final.log`、`docker-smoke-s7.py`、`s7-docker-smoke-final.log` | 实际身份登记与冻结 v1 请求经 HTTP/v3 RPC 成功，736 字节结果；插件和 Standalone SIGTERM 退出码均为 0；没有发布镜像 |
| 部署/安装合同 | `python3 test/scripts/test_package_install.py`、`test_start_stop.py`、`test_dev_entrypoints.py`；`s6-*-contracts.log` | 分别 21/21、12/12、5/5；批量升级回滚、共锁、用户 `.pending`、停止期限及正式开发入口均覆盖 |

首轮 `./scripts/verify.sh full` 在静态分析阶段退出 1；构建、两模式测试、架构门禁和格式已实际通过。分析期间补充 HTTP 头注释使长进程缓存的文件长度与内容不一致，完整诊断出现 `unterminated conditional directive`、类定义/注释截断；相同单元独立分析通过。冻结输入重跑 `./scripts/verify.sh tidy --all --mode debug` 后已无解析错误，仍有 8 处可选值访问告警。六文件修复后与隔离 PCHIP 一并定向重验通过，日志 s7-tidy-repair.log；最后两模式受影响各 9/9、ASan 调度 1/1、266 文件格式均通过。首次 full 与稳定输入 tidy 的非零退出均保留，最终结论由完整覆盖及受影响修复重验组成，没有将首轮 full 标记通过。

静态分析保留 301 条用户代码提示，完整分类与位置在 final-summary.json。命名、复杂度、函数规模和参数按值涉及既有数值记号、GTest 宏及所有权；3 个整数扩宽提示的运算范围均为受控 -3～3；物理模式与边界分支的相同计算符合既有合同；optional 先检查后返回值的 4 条建议维持仓库返回约定。1 条声明/定义参数名不一致属于可读性提示。未将提示级诊断清零解释为任务目标，也未关闭规则；运行通知的一处访问用最窄 NOLINT 说明调用者在 Impl::mutex 下确认通知存在的不变量。

ASan/UBSan 在独立 `build/asan` 中重建以下实际目标；Conan 依赖沿用 Debug 工具链。命令与本轮执行一致：

```bash
cmake --build build/asan -j 4 --target \
  dcp_acoustic_section_codec_test dcp_acoustic_solver_test dcp_environment_reader_test \
  dcp_plugin_runtime_test dcp_plugin_host_lifecycle_test dcp_master_job_registry_test \
  dcp_master_job_result_store_test dcp_master_http_server_test dcp_master_worker_service_test \
  dcp_master_runtime_consumer_test dcp_worker_plugin_client_test dcp_worker_task_service_test
ASAN_OPTIONS=detect_leaks=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/asan --output-on-failure -R \
'^(dcp_acoustic_(section_codec|solver)_test|dcp_environment_reader_test|dcp_plugin_(runtime|host_lifecycle)_test|dcp_master_(job_registry|job_result_store|http_server|worker_service|runtime_consumer)_test|dcp_worker_(plugin_client|task_service)_test)$'

cmake --build build/tsan-acoustic -j 4 --target \
  dcp_plugin_runtime_test dcp_environment_reader_test dcp_master_core_test dcp_worker_core_test
TSAN_OPTIONS=halt_on_error=1 ctest --test-dir build/tsan-acoustic --output-on-failure -R \
'^(dcp_plugin_runtime_test|dcp_environment_reader_test|dcp_master_core_test|dcp_worker_core_test)$'
```

新增 `report_sequence` 为内部控制合同：零值、重复、迟到报告拒绝，旧无序号 Worker 与 Master 必须同步升级。公网 HTTP v2、SDK ABI 与冻结正常 v1 帧保持原合同。systemd 模板仍采用 60 秒有限停止期限，CLI 本身不追加 SIGKILL；插件自身期限的退出码 2 与 systemd 最终 SIGKILL 是明确且不同的政策，长排空实例须同步调整配置和服务 drop-in。

未覆盖：aarch64 实机、systemd 服务实际激活、生产部署/发布。容器基础工具层的全新 apt/pip 网络初始化受到下载超时限制；已从有效工具层在全新 Conan 缓存恢复源码并重建全部依赖，最终当前源码镜像的构建、计算与停止均已实际通过。用户 `data/` 与原离线归档保留。

## 2026-10-03 全仓代码整改验证

当前整改起点为 `0b06b69144e9df0e8a4f9c2adf30a55d668119e4`；阶段、兼容性与两轴审查见
[代码整改记录](code-remediation-plan.md)。下方更早的声场集成记录为历史证据，不代表本次门禁。
环境为 Linux x86_64 / WSL Ubuntu 26.04 / GCC 15.2.0 / CMake 4.2.3 / Ninja 1.13.2 / LLVM 18.1.8。
本次日志统一位于 `build/verification/remediation/`。

| 检查 | 本次执行及证据 | 结果 |
|---|---|---|
| 起点基线 | `./scripts/build.sh debug`、`./scripts/build.sh release`，对应 `baseline-*-build.log`；`./scripts/run_tests.sh debug`、`./scripts/run_tests.sh release`，对应 `baseline-*-tests.log` | 两模式构建成功、各 70/70 测试通过 |
| 最终组合门禁 | `./scripts/verify.sh full`，`final-full.log` | exit 0；Debug 70/70（208.02 s）、Release 70/70（134.63 s）；254 文件格式、139 单元 tidy 和两模式依赖隔离均通过 |
| 全仓格式 | `./scripts/verify.sh format --all`；正式 LLVM 18 合同 `python3 test/scripts/test_verify.py` | 254 个手写文件格式通过，14 项合同通过 |
| 安装消费者 | full 中的 `dcp_scripts_component_packages_test` 与 `dcp_acoustic_sdk_install_test` | 两模式均通过五组件实际安装、两种 Model ABI、独立 SDK 编译和计算 |
| 独立原实现重放 | `python3 test/acoustic/reference/ReplayOriginal.py --global-dir /home/ss/workspace/Global --output build/verification/remediation/original-replay`，`original-replay.log` 及目录内 `report.json` | 18 组 TL 各 3 次逐值一致、6 组采样和 21 个观测值一致 |
| ASan/UBSan 首次专项 | `build/asan` 增量构建后执行下述 13 项 CTest；`asan-configure.log`、`asan-build.log`、`asan-tests.log` | 13/13 通过，128.29 s |
| ASan/UBSan 最后修复重检 | 同配置重建后执行 6 项受影响 CTest；`asan-final-affected.log` 记录实际命令 | 6/6 通过，67.90 s |
| 行为回归 | Standalone 同代排空、停止期间迟到完成、安装 pending 清理失败 | 各自先失败后通过；`p3-lifecycle-*`、`p3-runtime-race-*`、`p6-rollback-*` 日志 |
| 性能候选 | 完整 TlSolver::Solve 与后处理分别计时；2 大网格、1 小网格，预热 2 次、交错测量 7 次，独立进程峰值 | 两候选数值通过、端到端门槛未满足，均不采纳；见 [原始报告](remediation/code-performance-2026-10.json) |

最终全量首次尝试在 Release 遇到共享夹具的 GCC `array-bounds` 诊断，保留于
`final-full-first-attempt.log`。改为直接初始化深度数组并按场景调整，未降低告警级别。
随后完整检查发现 SDK 会话跨私有方法的 6 处可选值访问诊断，记录于
`final-full-tidy-first.log`。在 4 个实际借用点用具名引用和最窄的规则标注说明不变量，
规范复核确认：初始化成功后通信对象不重置，准备成功后结果直到编码结束才释放。
`sdk-final-tidy-repair.log` 的定向重检通过；之后再次执行完整入口，不降低错误级别。
另一次复验在打包期间同时更新随包验证文档，触发不同组件共享文档校验值冲突；
`final-full-doc-race.log` 保留该失败。固定全部源文件和文档后重新执行，不修改安装冲突保护规则。
关键合成数据回归不再以缺少全球数据为由跳过。
Debug/Release 的 CTest 明细均无跳过项，独立安装 SDK 的实际计算已执行。

Sanitizer 专项使用全工程 `-fsanitize=address,undefined -fno-omit-frame-pointer`，
沿用 Debug Conan toolchain、开启 `BUILD_TESTING`，按影响范围构建消费目标；未默认执行所有配置。

```bash
ASAN_OPTIONS=detect_leaks=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/asan --output-on-failure -R \
'^(dcp_acoustic_(solver|section_codec|tl_end_to_end|preparation|sdk_transport|sdk_core)_test|dcp_environment_reader_test|dcp_master_job_(service|result_store)_test|dcp_worker_app_lifecycle_test|dcp_plugin_(runtime|host_lifecycle)_test|dcp_standalone_app_lifecycle_test)$'
```

提示级诊断按职责评估：数值向量的按值参数和物理分支维持原计算语义；受容量接纳限制的
后处理索引保留原转换次序；回调按值传递保留所有权和公开合同；optional 成功返回值遵循仓库规则。
命名及复杂度提示包含原数值记号、私有 const 成员与 GTest 宏展开，不以清零提示为目标拆分类。
本次共 243 条用户代码提示，分类汇总见 `build/verification/remediation/final-summary.json`。
提示完整保留在日志中，不将 tidy 通过解释为零诊断。

最后重检覆盖声学端到端、准备、SDK transport、环境读取、Plugin Runtime 和宿主生命周期；
其余已通过的专项没有受最后修复影响。LSan 抑制仍仅针对已有 brpc 栈，不表示第三方泄漏已修复。
1D PCHIP 原对照的重复性限制保留；本次未执行 aarch64 实机、TSan、真实部署或发布。

## 阶段 P3 历史验证

- `./scripts/build.sh debug`：通过，日志 `build/debug/P3CanonicalBuild.log`。
- `./scripts/run_tests.sh debug --suite master --suite standalone --suite plugin --regex '^(dcp_master_|dcp_standalone_|dcp_model_process_test$)'`：命中 24 项，初次 23 通过、Standalone 旧脚本失败。
- 迁移后 `./scripts/run_tests.sh debug --suite standalone --regex '^dcp_standalone_e2e_test$'`：1/1 通过。真实 Standalone 与三个 dcp_model 进程覆盖两种 ABI、原错误码和 HTTP v2 原始下载。
- `python3 scripts/verify.py tidy --mode debug src/platform/master/Job/JobService.cpp test/master/integration/ExecutionOutcomeFlowTest.cpp test/master/system/MasterEndToEndTest.cpp test/plugins/integration/ModelProcessTest.cpp`：4 个单元通过；命名/复杂度仍有提示级诊断。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`：通过；测试分类脚本合同修正旧路径后 1/1 通过。
- 上述门禁覆盖本阶段正式 Job/HTTP 消费者；旧宿主和 v1 脚本的最终删除以及声场/SDK 验收尚未完成。

## 历史声场集成验证记录（早于代码整改）

环境：Linux x86_64 / GCC 15.2 / C++17 / LLVM 18，WSL Ubuntu 26.04。
本任务未迁移生产库，未修改 Global 和用户环境数据；保留原有工作区改动，运行与安装均在独立测试目录。
以下记录区分阶段证据与最终门禁；没有执行或失败的检查不标记通过。

| 检查 | 实际命令/证据 | 结论 |
|---|---|---|
| 原实现重放 | `python3 test/acoustic/reference/ReplayOriginal.py --global-dir /home/ss/workspace/Global --output build/verification/OriginalReferenceFinal` | 18 TL 各 3 次逐值一致；6 采样、21 观测值一致 |
| 新求解/准备对照 | `build/debug/P8NumericalBuildTests.log`、`build/debug/FinalLastConsumerTestsRepair.log` | 24 求解对照通过；准备阶段补充底质容量输入回归，随最后消费者重检通过 |
| 正式最大规模 | `build/debug/P8CapacityProfilesMeasured.log` | 独立 5 profile 通过，见下表 |
| 独立 SDK 安装消费 | `build/debug/P9ComponentsSmoke.log` | CMake 独立编译与实际 SDK 计算通过 |
| 五组件阶段消费 | `build/debug/P9ActualComponentsConsumer.log` | 打包、组合安装、两类程序、原 Model 导入、SDK 计算及定向卸载通过 |
| 当前源码包实际消费 | `python3 test/scripts/test_component_packages.py --build-dir build/debug` 及 `build/release`；两目录的 `FinalPackageConsumer.log` | 两种模式各五组件均通过；包含最后 HTTP 修正和随包验证报告，SDK 实际计算为 30 深度点 × 11 距离点 |
| 合成 NetCDF 安装消费 | `python3 test/scripts/test_component_packages.py --build-dir build/debug --reuse-packages --synthetic-environment`，`build/debug/FinalSyntheticConsumer.log` | 通过；在缺少用户全球数据的 CI 中验证同一安装消费通路 |
| 运维/进程链 | `build/debug/P9OpsAndProcessGate.log` | 所选 9 CTest 通过，含单/双 Worker 与 Standalone |
| Debug 正式构建 | `./scripts/build.sh debug`，`build/debug/FinalDebugBuild.log`、`build/debug/FinalReviewedBuild.log` | 通过；后续测试入口增量编译最后修改的消费者 |
| Debug 全套首次 | `./scripts/run_tests.sh debug -- --parallel 4`，`build/debug/FinalDebugTests.log` | 68/70 通过；2 项测试迁移问题已定位，不算全套通过 |
| Debug 全套修正后 | `./scripts/run_tests.sh debug -- --parallel 4`，`build/debug/FinalDebugComplete.log` | 70/70 通过，164.81 s |
| Debug 最后消费者 | `./scripts/run_tests.sh debug --regex 'acoustic\|plugin_host_lifecycle\|worker_client\|plugin_client' -- --parallel 3`，`build/debug/FinalLastConsumerTestsRepair.log` | 11/11 通过；覆盖准备输入、SDK HTTP 和安装消费者 |
| Debug 测试可选值修正 | `./scripts/run_tests.sh debug --regex 'execution_v3_codec\|plugin_descriptor\|execution_instance\|master_worker_service\|model_process\|worker_plugin_directory\|worker_plugin_service' -- --parallel 3`，`build/debug/FinalGuardConsumerTests.log` | 7/7 通过 |
| Release 正式构建 | `./scripts/build.sh release`，`build/release/FinalReleaseBuild.log`、`build/release/FinalIncrementalReleaseBuild.log` | 通过；后者重新编译最后的 SDK HTTP 修正 |
| Release 全套 | `./scripts/run_tests.sh release -- --parallel 4`，`build/release/FinalReleaseTests.log` | 70/70 通过，117.64 s；早于最后的 HTTP 和测试可选值修正 |
| Release 最后消费者 | `./scripts/run_tests.sh release --regex 'acoustic\|plugin_host_lifecycle\|worker_client\|plugin_client\|execution_v3_codec\|plugin_descriptor\|execution_instance\|master_worker_service\|model_process\|worker_plugin_directory\|worker_plugin_service' -- --parallel 3`，`build/release/FinalAffectedReleaseTests.log` | 18/18 通过，13.17 s；补齐上述最后修改的消费者和安装消费 |
| 依赖隔离 | `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 及 `build/release`，两目录的 `FinalDependencies.log` | 两种模式均通过，包含实际头依赖、生产禁链和动态库检查 |
| 涉及文件格式 | `python3 scripts/verify.py format <所选文件>`，`build/debug/FinalFormatSelection.json`、`build/debug/FinalChangedFormat.log` | 242 文件通过；清单包含改动和新建的手写 C++ 文件，未包含已删除文件或原实现重放模板 |
| 全仓格式 | `python3 scripts/verify.py format --all`，`build/debug/FinalAllFormat.log` | 失败：4 个未修改的历史 Bellhop 测试文件，见下文 |
| 涉及编译单元静态分析 | `python3 scripts/verify.py tidy --mode debug <所选编译单元>`，`build/debug/FinalTidySelection.json`、`FinalTidy.log`、`FinalTidyRepair.log` | 130 单元初次发现诊断；其余已通过的单元保留结果，10 个修正/受影响单元重检通过；不是全仓 tidy |
| ASan/UBSan | 下方命令；`build/asan/FinalSanitizerRecheck.log` | 9/9 通过，52.42 s；LeakSanitizer 精确抑制边界见下文 |

首次两项失败为旧宿主/Proto 测试目录断言及并发用例错误假定频率变化必然改变 TL。
它们已同步当前目标和不同声源深度；相关正式 SDK 并发、经度接缝和 HTTP 存储指标已重检通过。
参考文档缺失 calc_function_name 已补齐，修正后的 Debug/Release 全套均通过。
最后修改的消费者随后增量重检，未重复执行不受这些修改影响的测试。

### 两轴审查结论

**规范审查**：发现安装状态目录/锁文件的链接逃逸，以及启动记录写入失败遗留子进程。
已增加路径校验、原子状态写入和仅针对新建失管子进程的失败回滚；对应失败路径测试通过。
普通 Stop 继续保持 SIGTERM 语义，外部算法不承诺强制取消。

**需求审查**：发现单源错误应用观测、解码临时结果漏算预算、公开告警缺失。
已修正生效分支，采用保守结果预留并在下载前限制实际字节，贯通有界告警及配对来源校验。
复查发现未使用观测的复制，又改为借用请求和显式生效开关；显式底质容量在读取前校验。
两轴审查复核均无剩余阻断项，相关行为由最后的 SDK/协议/准备消费者覆盖。

### 静态检查边界

130 个编译单元的初次 tidy 失败记录保留。修正 GTest 断言未建立可选值可访问条件的问题，
测试改为直接检查同一次查询取得的值；并重检受影响 HTTP、Worker 和测试单元。
初次检查期间有一个头文件正在写入而被读取，产生暂态 NUL 诊断；保存文件没有 NUL，
对应 WorkerClient 编译单元重检通过，后续检查期间不并发写入被分析文件。
未知枚举值输入测试和依赖顺序构造的 ModelWorker 成员布局，分别在最窄位置以明确规则名
和中文理由说明分析器诊断；没有关闭目录级检查或降低 -Werror。
命名/复杂度/按值回调等提示按接口职责评估，不以消除提示为理由创建包装或改变借用合同。

全仓格式未通过的四个文件均已用 `git diff --quiet HEAD -- <文件>` 确认未修改：

- `test/algorithm/bellhop/integration/CalculationTest.cpp`
- `test/algorithm/bellhop/system/EndToEndTest.cpp`
- `test/algorithm/bellhop/unit/InterfaceTest.cpp`
- `test/algorithm/bellhop/unit/ParamsTest.cpp`

这些属于范围外历史格式问题，影响全仓格式/完整组合门禁；建议另行安排仅格式整改。
本任务没有重排这些文件，也没有把 `verify.py full` 标为通过。

### 内存与生命周期专项

专项使用全工程编译参数，使求解、环境、SDK、结果存储和插件生命周期的调用者一并受检：

```bash
cmake -S . -B build/asan -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/home/ss/workspace/dcp/build/debug/conan_toolchain.cmake \
  -DDCP_USE_CONAN=ON -DBUILD_TESTING=ON -DDCP_ENABLE_CLANG_TIDY=OFF \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DDCP_ACOUSTIC_SANITIZERS=OFF

cmake --build build/asan -j 2 --target \
  dcp_acoustic_solver_test dcp_acoustic_section_codec_test dcp_acoustic_preparation_test \
  dcp_acoustic_sdk_core_test dcp_acoustic_sdk_transport_test dcp_environment_reader_test \
  dcp_plugin_runtime_test dcp_plugin_host_lifecycle_test dcp_master_job_result_store_test

ASAN_OPTIONS=detect_leaks=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS="suppressions=$(pwd)/test/sanitizers/BrpcLeak.supp:print_suppressions=1" \
ctest --test-dir build/asan --output-on-failure --parallel 1 \
  -R '^dcp_(acoustic_(solver|section_codec|preparation|sdk_core|sdk_transport)|environment_reader|plugin_runtime|plugin_host_lifecycle|master_job_result_store)_test$'
```

初次 7/9 通过，SDK 原始 HTTP send 入口未初始化请求时钟，UBSan 报告时间点相减溢出；
改用公开 Get/Post 入口并验证单个 Content-Type、总超时分类和无重试后，相关消费者通过。
另一个报告为 brpc 1.17.0 Server::StartInternal 有意保留的 KeyTablePool。
保持 detect_leaks=1，以 `test/sanitizers/BrpcLeak.supp` 只匹配该上游函数；
最终日志实际匹配 16 allocations / 1408 bytes，详见
[专项说明](../test/sanitizers/README.md) 与 `build/asan/Testing/Temporary/LastTest.log`。
重检 9/9 通过，没有禁用 DCP 对象泄漏检查；TSan 没有执行，不把 ASan/UBSan 当作数据竞争证明。

### 交付归档

最终包位于 `build/dist/`，按 Debug/Release 和五个组件区分，配套 `.sha256`。
本机目标为 linux-x86_64；旧命名归档保留，不作为本次交付证据。
安装消费通过后仅同步本报告的最终文字，再用相同组件命令生成归档；计算代码和配置不再变动。
归档清单校验各组件验证报告的内容摘要，以及文件清单记录和 sidecar 摘要。

```bash
for mode in debug release; do
  ./scripts/build/package.sh distributed "$mode"
  ./scripts/build/package.sh standalone "$mode"
  ./scripts/build/package.sh plugin acoustic_tl "$mode"
  ./scripts/build/package.sh plugin model "$mode"
  ./scripts/build/package.sh sdk acoustic "$mode"
done
```

该步骤不安装到生产目录、不启用 systemd 服务、不提交或发布。

### 容量 profile 与测量口径

下面是单线程求解、正式 HTTP + 两个 RPC 跳的独立配置，输入为合成平底/声速；
不是从真实全球环境推导的完整业务输入。KiB 为 `/proc/<pid>/status` 的 VmHWM。

| profile | 网格点 | 射线 | 阵元 | 输入/结果 bytes | 时延 ms | Master+Worker+client HWM KiB | Plugin HWM KiB |
|---|---:|---:|---:|---:|---:|---:|---:|
| typical | 561 | 91 | 0 | 247 / 5161 | 266 | 58404 | 40356 |
| large_grid | 262144 | 31 | 0 | 251 / 2107574 | 3114 | 66572 | 45932 |
| max_cells | 2097152 | 31 | 0 | 251 / 16801975 | 24308 | 168964 | 91152 |
| max_rays_small_grid | 64 | 100000 | 0 | 251 / 820 | 8440 | 169136 | 91152 |
| max_elements_small_grid | 121 | 31 | 64 | 255 / 1328 | 5435 | 169312 | 91152 |

这五组顺序运行于同一测试进程和同一 Plugin；HWM 是累计峰值，不是每组增量，也未分开 Master/Worker/client。
最大网格使用 90 s 任务预算；默认 20 s 测试预算第一次超时，不能把超时当成算法已经停止。
各 profile 分别证明对应规模，不能把最大网格、射线、阵元、线程同时组合。
插件工作内存默认 256 MiB，SDK 窗口/输入/缓冲/输出默认 4/16 MiB/64 MiB/256 MiB，
Master 存储默认 1 GiB、单结果 128 MiB、下载 16，成功 TTL 使用显式配置。
预算是分配估计和接纳上限，不宣称为进程 RSS 硬上限。

人工重放容量测试：

```bash
build/debug/test/acoustic/dcp_acoustic_tl_end_to_end_test \
  --gtest_also_run_disabled_tests \
  --gtest_filter=AcousticTlEndToEndTest.DISABLED_ReportsIndependentDeclaredCapacityProfilesThroughFormalBinaryChain
```

真实数据、ACT 配对与四任务窗口的 DISABLED_ReportsSdkWindowWithRealEnvironment 已通过：
10 个任务、1509508 个汇总网格点、12076064 TL bytes，37252 ms；
Master+Worker+SDK HWM 从 58516 KiB 增至 143632 KiB，Plugin HWM 50000 KiB；
采样存储峰值 used/reserved 为 24390542/9990720 bytes。
证据为 build/debug/P8SdkWindowMeasured.log。存储值是回调采样峰值，未声称连续监测峰值；
此测量早于告警和解码预算审查修复，数值及容量规模仍适用，最终行为以后续回归为准。
绝对运行时间不作为共享 CI 的性能阈值。

### 替代覆盖与限制

旧 v2 注册/运行适配、数值身份/路由和两类 Host 测试已删除。
对应行为由 ExecutionV3Codec、PluginDescriptor、PluginRuntimeRpc、PluginHostLifecycle、
PluginReleaseCatalog/WorkerReleaseDirectory、ExecutionInstance、ModelProcess 和 HTTP/Standalone 消费者覆盖。
新客户端测试覆盖不透明字节、原错误码、请求/Channel 所有权、销毁、无重试与旧实例迟到回调。
结果存储覆盖预留、发布、TTL/墓碑、不提前淘汰、下载期间清理、写入/读取/删除失败和目录独占。

数值结论不包含完整旧 TaskClient/底质自动查询部署、温盐转声速和原 1D PCHIP 重复性。
SDK 二维环境采用原 Quad；经度 0 的首列规范化单独验证并明确与旧接缝错误的差异。
aarch64 未实机验证；Linux x86_64 通过不能用于证明另一架构可运行。


## 2026-10-03 内存声场模块重构验证

本轮将声学模块收窄为 `TlSolver::Solve(SectionInput, SolverControl)`，同步迁移协议消息、SDK 准备与消费者。
以下为本轮实际验证，不沿用上方历史通过记录。证据目录为
`build/verification/acoustic-memory-refactor/`，原实现重放使用独立的新目录
`build/verification/acoustic-memory-refactor-original/`；均未覆盖以前的证据。

### 本轮结果

| 验证 | 实际范围与结果 |
|---|---|
| 改造前基线 | Debug acoustic/environment 9/9；保存 SDK 符号及旧 v1 输入 321 字节、结果 327 字节 |
| 正式构建 | `./scripts/build.sh debug`、`./scripts/build.sh release` 均成功 |
| 声学与环境 | Debug、Release 各 10/10；最后共享容量与初始化调整后再次各 10/10 |
| 平台与门禁回归 | 两配置各 5/5；门禁增补缺失证据拒绝后，脚本测试各 1/1（内部 17 个用例） |
| 实际依赖 | Debug、Release 均通过目标直接/传递禁链和实际头包含检查；缺少声学编译记录、对象或有效依赖会失败 |
| 原核数值 | 现有 18 组单线程 TL 逐值相等；独立原实现每组重放 3 次，最大绝对差异 0；6 组采样、21 个观测值全部相等 |
| 协议兼容 | 冻结 v1 输入/结果可解码，新编码字节一致；double、关联、来源、告警、畸形帧及规模回归通过 |
| SDK 兼容 | Debug、Release 各 6 项导出符号（含版本符号）与改造前一致；公开头、VERSION、proto 和生产身份资源未改 |
| 安装消费 | 两配置均通过现有独立安装消费者，实际编译、动态加载、正式链路计算通过 |
| LLVM 18 | 涉及的 58 个手写头/实现格式通过；共 31 个编译单元完成 Debug 静态检查，阻断诊断修正后通过 |
| ASan/UBSan | 全链所选 11/11；最终准备/规划调整的 4 个消费者重检 4/4 |
| 审查及工作区 | 规范轴无硬违反，1 个依赖门禁建议已落实；方案轴 1 个文档旧路径已修正；`git diff --check` 通过，原用户改动保持原样 |

声学与环境的 10 项为：`dcp_acoustic_contract_test`、`dcp_acoustic_solver_test`、
`dcp_acoustic_section_codec_test`、`dcp_acoustic_tl_executor_test`、`dcp_acoustic_tl_end_to_end_test`、
`dcp_acoustic_preparation_test`、`dcp_acoustic_sdk_transport_test`、`dcp_acoustic_sdk_core_test`、
`dcp_acoustic_sdk_install_test`、`dcp_environment_reader_test`。
新增合同测试只链接数值合同，不链接求解器或 protobuf。求解消费者和消费者测试仅调用 Solve，
不包含 Internal 头；原 Engine 文件及 SourceManifest 与迁移前逐字节一致。

### 实际主命令

```bash
for mode in debug release; do
    ./scripts/build.sh "$mode"
    ./scripts/run_tests.sh "$mode" --suite acoustic --suite environment -- --parallel 3
    ./scripts/run_tests.sh "$mode" \
        --regex '^(dcp_(master|worker)_core_test|dcp_plugin_(runtime|host_lifecycle)_test|dcp_scripts_target_dependencies_test)$' \
        -- --parallel 3
    python3 scripts/ci/check-target-dependencies.py --build-dir "build/$mode"
done
python3 test/acoustic/reference/ReplayOriginal.py \
    --global-dir /home/ss/workspace/Global \
    --output build/verification/acoustic-memory-refactor-original
nm -D --defined-only build/debug/src/sdk/acoustic/libdcp_acoustic.so.2.2.0
nm -D --defined-only build/release/src/sdk/acoustic/libdcp_acoustic.so.2.2.0
git diff --check
```

主构建日志为 `{debug,release}-build.log`，平台日志为 `{debug,release}-platform.log`，
最后消费者日志为 `{debug,release}-consumers-final.log`，最终依赖日志为
`{debug,release}-dependencies-final.log`。符号对比忽略地址，比较类型、名称及版本，详见
`sdk-symbols-before.txt`、`sdk-symbols-{debug,release}-after.txt`。

格式使用 `./scripts/verify.sh format <本轮文件列表>`，文件列表包含 `changed-cpp.txt` 的 37 个文件与
迁移的 21 个 Engine 头/实现；日志 `format-final.log`。
静态分析使用 `./scripts/verify.sh tidy --mode debug <编译单元列表>`，先检查 `tidy-units.txt` 的
30 个实现及消费者，随后对 4 个修正单元重检并增加 TaskPlanner.cpp（合计 31 个唯一编译单元）。
证据为 `tidy-recheck.log`、`tidy-repair.log`、`tidy-planner.log`。提示级命名、复杂度和原核诊断仍保留，
没有为降低指标拆分模块或改动原引擎。

### 本轮内存检查与初次失败记录

沿用本文件现有 `build/asan` 配置：全工程 `-fsanitize=address,undefined -fno-omit-frame-pointer`，
`DCP_ACOUSTIC_SANITIZERS=OFF`，构建并行 2；测试并行 1，开启 detect_leaks、strict_string_checks 和
UBSan halt_on_error。11 项为声学 suite 去掉安装测试的 8 项，加 environment_reader、plugin_runtime、
plugin_host_lifecycle。最后重检 preparation、sdk_core、sdk_transport、tl_end_to_end 四项。
对应 `asan-configure.log`、`asan-build.log`、`asan-tests.log`、`asan-rebuild-final.log`、
`asan-consumers-final.log`。只保留既有 `BrpcLeak.supp` 对 `brpc::Server::StartInternal` 的精确抑制；
最终重检实际匹配 2 allocations / 176 bytes，完整通过输出保存于 `asan-last-test-final.log`。
没有新增宽泛抑制或关闭泄漏检测。

阶段 3 首次 9/10：ACT/MIX 本地参考在入口迁移后仍传单源模式，观测因此未应用。
明确本地参考的 ACT 模式后 2/2 专项及整套 10/10 通过，未重录数值期望。
静态分析最初的消费者路径误写为 Main.cpp，已纠正为 AcousticTlMain.cpp；随后的两项阻断分别为
准备结果在设置频率前经 variant 移动的未初始化诊断，以及故意非法枚举输入的分析诊断。
准备结果改为先在 variant 内补齐标量后移动；非法枚举测试仅对该构造行注明精确 NOLINT 原因。
修正后 4 个相关单元通过，其余已检查结果仍适用。

本轮未跑全仓所有测试、TSan 或 aarch64 实机；ASan/UBSan 不代表数据竞争证明。
1D PCHIP 原对照重复性限制继续保留，不声明全部数值分支等价。
未重放 TaskClient、原底质查询或温盐转声速；未部署、发布或修改生产身份登记。

### 清理与提交收尾

用户后续授权清理残留并按阶段提交。已删除 3 个未跟踪 Python 字节码文件，移除 11 个空目录，
包括旧 Acoustic Codec、旧 bellhop 测试树、master/support 和缓存目录；所有删除目标均核对位于
仓库内，未使用递归清理。补充 `__pycache__/` 和 `*.py[cod]` 忽略规则并通过 `git check-ignore` 核对。
原有 AGENTS.md 修改、plugins/README.md 删除、离线依赖包和 data/ 保留在工作区，未纳入本轮提交。
源码、数值夹具和上述验收产物未因清理改变；提交前再次检查 `git diff --check` 和兼容夹具逐字节一致。
本次收尾只调整忽略规则和说明文档，沿用上文已完成的构建与行为验证，没有重复运行整套测试。

## 2026-10-03 后续设计复核与端到端复验

本次按用户对模块设计、遗留项及端到端能力的追问进行核查，生产代码未修改。
revision 为 4df85f1（完整值见 revision.txt）；证据统一位于
build/verification/acoustic-design-audit-t2xpgjwb/。建议实施步骤见
历史 `acoustic-integration-plan.md` 第 20 节（当前仓库已无该文件，保留此处历史引用说明）。
以下记录是实施前审计；后续阶段另记实际结果，不能将其重复计为整改后的通过证据。

### 实际执行

| 检查 | 命令/范围 | 结果 |
|---|---|---|
| Debug 正式链路及安装 | ./scripts/run_tests.sh debug --regex '^(dcp_acoustic_tl_end_to_end_test\|dcp_acoustic_sdk_install_test)$' -- --parallel 1 | 2/2；端到端程序内部 9/9 |
| Release 正式链路及安装 | 同一入口将模式改为 release | 2/2；端到端程序内部 9/9 |
| 真实环境 ACT | Release 端到端程序显式开启 DISABLED_ReportsSdkWindowWithRealEnvironment | 1/1，无跳过；5 断面、10 任务、窗口 4，1509508 个汇总点 |
| 安装 SDK 与真实数据 | python3 test/scripts/test_acoustic_sdk_install.py --build-dir build/release --data-dir data | 通过；30×11 点，最小 TL 56.009 dB |
| 四个独立进程 | 证据目录 DistributedSdkAudit.py；基于现有安装消费者将 Standalone 启动替换为独立 Master/Worker | 通过；独立客户端实际计算，三个服务进程退出码均为 0 |
| PCHIP 最小复现 | 证据目录 PchipProbe.cpp，经公开 Solve 调用现有 ASan/UBSan Debug 求解库 | 2 点成功；3、4 点均触发 Eigen 索引断言，退出 -6（SIGABRT） |

实际完整命令、耗时和日志名记录在 runs.json 与 pchip-probe.json，汇总为 audit-summary.json。
真实数据场景使用 data/sp_1.nc 与 data/GEBCO_2026.nc；本次未因缺少数据跳过。
ACT 场景本次 Calculate 耗时 1715 ms，只是本机这次观测值，不与旧 Debug 测量直接比较，
不据此宣称性能改善。四进程临时驱动尚未注册为固定 CTest。

### 新确认缺陷及原结论修正

一维 PCHIP 不是仅有“原实现重复性未证实”的验证限制。
当前 InputContract 接受三点及四点剖面，而 Pchip.cpp 的 HDel 端点调用涉及读取数组末端以外的元素；
上述公开入口探针已确认断言终止。原 Global 同源代码也包含该索引模式。

另有 csWork 仅拷贝首列而 CSpline 读取首行各列的初始化覆盖风险，尚需独立诊断；
本次没有把该风险表述为已验证的完整重复性根因。
现有 ASan 构建首先触发的是 Eigen 索引断言，未产生 ASan 堆越界报告。

SDK 二维环境会采用有效 Quad，因此其端到端通过不能覆盖该一维分支。
本次也未运行全算法分支、TSan、aarch64 实机或生产部署。
当前必须先处理 PCHIP 缺陷，再进行后续状态与预算重构；不得沿用前轮“无剩余阻断项”
推断当前所有合法算法分支安全。旧 18 组夹具及其原通过证据未被重录或修改。

## 声场整改实施：阶段 0—1（2026-10-03）

证据根为 `build/verification/acoustic-remediation-s1drpksg/`。阶段 0 保存既有工作区差异、
公开头摘要和 SDK 导出符号、Release 对照库与编译命令；未包含数据或离线缓存。
阶段 1 修正 PCHIP 两端零基索引及完整节点值行初始化，原核来源摘要、18 组夹具和重放模板不变。

| 实际检查 | 命令/选择 | 结果 |
|---|---|---|
| 公开入口红色 | Debug solver，PchipHandlesTwoThreeFourAndLongProfilesWithRepeatableOwnedFields | 修复前 Eigen 断言退出；pchip-public-red.log |
| 隔离红色 | RunPchipDiagnostics.py | 1/8 成功，其余 7 项断言；build/verification/pchip-diagnostics-red/ |
| Debug | run_tests.sh debug，solver/pchip_diagnostic | 2/2；求解 29/29，性质 8/8；phase1-debug-green.log |
| Release | 同上 release | 2/2；求解 29/29，性质 8/8；phase1-release-green.log |
| 正式插件 | 两模式 tl_end_to_end | 各 10/10；包含 3/4 点 PCHIP 与后续请求；phase1-debug.log、phase1-release.log |
| ASan/UBSan | 原 build/asan 全工程配置；solver 的两个 PCHIP 用例 | 2/2；phase1-asan-green.log |
| 独立污染诊断 | clang++-18、ASan/UBSan、5 种污染各重复 3 次 | 两次 8/8；build/verification/pchip-diagnostics-green/ |
| 同线程数数值 | SolverAudit，18 用例 × 1/2/4/8 线程 | 72 份字段与原基线逐字节一致；phase1-reference/ |
| 数值缺陷正常基线 | 修复后 4 个 PCHIP 输入 × 4 个线程配置 | 16 份正常字段保存，不宣称与旧未定义行为等价 |
| 格式与分析 | LLVM 18 改动手写文件；Debug Pchip、solver、E2E | 格式通过；tidy 无阻断诊断，提示保留于 phase1-tidy.log |

新增测试初次错误要求 PCHIP 与线性插值字段位级相同，已删除这一跨算法断言，
改为 PCHIP 自身重复一致、有限值及独立系数性质；旧 18 组严格比较仍保留。
初次整套 ASan 的 28 个其他用例成功，但整个 CTest 因该断言失败；没有将该次运行记为通过。
修正后的阶段专项是上述两个用例，整套 ASan 将在最终验收重跑。
本阶段未执行 TSan、完整原实现重放、aarch64 或生产部署。

## 声场整改实施：阶段 2（2026-10-04）

证据仍在 acoustic-remediation-s1drpksg。Release 求解 29/29；Debug 通过 solver、
tl_executor、tl_end_to_end 三个 CTest（内部求解 29/29、正式链路 10/10）。Release
执行器、正式链路及依赖检查器脚本 3/3，日志 phase2-check-0/1.log。
SolverAuditPhase2 对照阶段 1 的 72 个原配置和 16 个 PCHIP 配置，实际轴、全 TL、
统计和有效标量逐字节相同；输出位于 phase2-reference。LLVM 18 格式与 Debug 三个
改动实现的 tidy 通过，无阻断诊断，提示日志 phase2-tidy.log。
该阶段保持原预算和分配时机，尚未实施预算修正；没有重复计入阶段 1 的 ASan 结果。

### 声场完整整改：阶段 3（实际分配预算）

本轮证据仍在 `build/verification/acoustic-remediation-s1drpksg/`，数值基线为阶段 1 修复后的产物。
输入合同成功结果只含标量，`ApplyTo` 保留原浮点运算顺序；分配记录直接确认十次合法检查及应用均为零次分配。
引擎存储、轴转换临时量、阵元、声压、TL 平滑、filtered 及实际 histogram 在分配前核对同时存活量。
预算计入输入实际 capacity 和 Eigen 自行申请的对齐预留，不承诺线程栈、分配器元数据或 RSS 限额。

实际执行：

- `cmake --build build/{debug,release} --target dcp_acoustic_contract_test dcp_acoustic_solver_test dcp_acoustic_sdk_core_test dcp_acoustic_tl_executor_test dcp_acoustic_tl_end_to_end_test -j3`；Release 的已通过合同/核心目标未重复编译。
- `ctest --test-dir build/{debug,release} --output-on-failure -R '^dcp_acoustic_(contract|solver|sdk_core|tl_executor|tl_end_to_end)_test$' --parallel 3`：各 5/5 通过；求解器 32 个用例。
- `SolverAuditPhase3` 核对原 18 场景 × 1/2/4/8 线程和四个修正后的 PCHIP 场景 × 同四线程配置，共 88 份输出全部逐值相同，记录 `phase3-numerical-comparison.json`。
- 公开 Solve 二分预算诊断：20 个插值/阵列/线程场景，A−1 为输入容量失败、A 为工作容量失败、B−1 为工作容量失败、B 成功；实际分配峰值不超过 B，退出后所记录分配全部释放。
- 同一 5×5 网格/8 射线场景的输入阈值由 67088–67168 B 修正为 3608–3920 B，成功阈值由 68288–71568 B 修正为 4288–8128 B。明细及旧/新输出在 `budget-audit-comparison.json`；这是存储规则修正，不能作为性能结论。
- LLVM 18 格式和 Debug 静态分析覆盖改动实现、共享头消费者及分配记录器；原核函数规模等提示保留，未全局降低告警。

完整 Sanitizer、安装消费者、真实数据及全工程质量检查留待最终阶段，不以本阶段的普通构建替代。

### 声场完整整改：阶段 4（SDK 单一任务计划）

本轮证据目录 `build/verification/acoustic-remediation-s1drpksg/`。
角色规划在读取文件前完成，回执仅在完整校验及接管成功后增加进度；单源忽略观测并告警、ACT/MIX 发射后接收共用准备环境的行为保留。

- Debug/Release 构建 SDK core、preparation、transport、tl_end_to_end 和 SDK 动态库/正式插件；以 `ctest --test-dir build/<mode> --output-on-failure -R '^dcp_acoustic_(sdk_core|preparation|sdk_transport|tl_end_to_end|sdk_install)_test$' --parallel 3` 选中并通过各 5/5。
- 新回归覆盖只校验被选角色的深度、Single/ACT/MIX 计划、重复/篡改不覆盖已接收槽位，并继续保留原 5/6 倍总结果预留边界。
- 10 个手写文件 LLVM 18 格式检查通过；Debug 静态分析覆盖任务规划、汇总、准备、客户端和直接消费者。GTest optional 断言不能被静态分析识别的三处访问已用显式分支建立不变量，未新增抑制。
- 首次构建遗漏准备测试对旧 `InputContract.effectiveParameters` 的引用，记录在 `phase4-debug-tests.log`；修复后的日志单独保留。首次静态分析的三个错误也保留在 `phase4-tidy.log`，不能计为通过。

本阶段安装消费仍为默认 Standalone；四进程默认回归注册及全部真实数据拓扑验收在阶段 6 完成。

### 声场完整整改：阶段 5（环境读取独立模型）

环境自有 `DatasetLayout`、`DatasetSelection`、`SourceRecord`，不再链接声学值类型；观测应用标志仅由 SDK 准备层维护。
SDK 的 `EnvironmentSelection` 完整转换所有枚举及字段，来源字符串和采样数组移动交付。共享环境夹具已移除 SDK 头依赖。

证据目录仍为 `build/verification/acoustic-remediation-s1drpksg/`，完整命令在 `phase5-handoff.md`：

- `./scripts/run_tests.sh {debug,release} --suite environment -- --parallel 3`：各 1/1 CTest、7/7 内部用例；四个真实数据源未跳过。
- `./scripts/run_tests.sh {debug,release} --regex '^(dcp_acoustic_(preparation|sdk_transport|section_codec|tl_end_to_end|sdk_install)_test|dcp_scripts_target_dependencies_test)$' -- --parallel 3`：各 6/6；准备 7、传输 8、Codec 6、正式 E2E 10、依赖脚本 21 个内部用例。
- 来源移动修改后重检 environment/preparation/tl_end_to_end：各 3/3；原 6 组采样和 21 个观测值实际执行未跳过。
- 直接、传递、别名、库路径和实际头闭包非法依赖均被门禁拒绝；环境 reader/fixture 配置存在却缺编译证据时失败，未配置的测试目标不误报为缺失。
- 16 个手写文件 LLVM 18 格式通过；Debug 静态分析 12 单元中两个非法枚举测试使用已有精确标注复验通过，最终 Preparer 另行复验通过。无宽泛抑制。
- 双配置 SDK 导出六项与阶段 4 相同；公共 SDK 头、v1 schema 和旧期望夹具没有修改。

早先错误目标名、空选择及两个故意非法枚举的静态检查失败日志全部保留，不作为通过证据。
本阶段未另跑完整质量、Sanitizer、性能及 aarch64 实机；最终专项分别记录。

### 声场完整整改：并发取消后的分配异常补充修复

公开回归证实：两个停止回调同时执行时，较早的取消会覆盖稍后的 `std::bad_alloc`。
求解对象现单独保存分配异常，在全部工作线程结束后优先传播；普通异常仍保留既有首个失败语义。
新增状态的存储计入对象自身预算，因此最终阈值相较阶段 3 增加一个异常指针的实际大小。

- 红色证据 `parallel-allocation-red.log`：期望分配异常，原实现返回普通取消，测试失败。
- Debug/Release 的 solver 全套随阶段 6 各 33/33 通过；专项重复五次通过，普通取消及恢复调用同样覆盖。
- LLVM 18 格式及 Debug `SectionSolve.cpp`、`TlSolverTest.cpp` 静态分析通过，记录 `parallel-allocation-root-0.log`。
- 独立 GCC 15 TSan 构建的求解器全套 33/33 通过，289.18 秒，记录 `parallel-allocation-root-1.log`；未新增抑制。
- 一次有时间上限的重复诊断在第二轮超时，原日志保留，不计为通过。

### 声场完整整改：阶段 6（正式安装与四进程回归）

`test_acoustic_sdk_install.py --mode standalone|distributed` 默认仍为 Standalone。
新增 distributed CTest 使用已安装 SDK 的外部消费者与独立 Master、Worker、插件，使用临时身份库和合成 NetCDF。
显式真实数据入口缺文件即失败，失败目录及日志保留；正常完成按插件、Worker、Master 逆序停止，强制杀死或非零退出均失败。

证据目录仍为 `build/verification/acoustic-remediation-s1drpksg/`，实际执行：

- 两配置构建 SDK、插件、solver、正式 E2E、Master、Worker、Standalone 和 fixture tool。
- `./scripts/run_tests.sh <mode> --regex '^(dcp_acoustic_(solver|tl_end_to_end|sdk_install|sdk_install_contract|sdk_distributed)_test|dcp_plugin_(runtime|host_lifecycle)_test)$' -- --parallel 3`：Debug/Release 各 7/7，分别 58.59/7.07 秒；solver 33/33，E2E 10/10。
- 安装脚本失败路径合同 3/3：无效 mode、显式缺失数据、仅自有临时目录清理、逆序停止及即使退出码为零但曾强制杀死仍失败。
- `python3 test/scripts/test_acoustic_sdk_install.py --build-dir build/<mode> --mode <standalone|distributed> --data-dir data`：四种组合全部通过，无 skip；每次 30×11、真实最小值约 56.009 dB，所有子进程正常退出。
- 两配置运行 `AcousticTlEndToEndTest.DISABLED_ReportsSdkWindowWithRealEnvironment`：各通过；5 方位、ACT 10 任务、窗口 4，汇总 1,509,508 格、12,076,064 TL 字节。日志 `phase6-<mode>-act-real.log`；显式数据前提现为断言，缺失不能记作通过。
- 正式 E2E 覆盖 PCHIP 3/4 点后进程仍能处理下一请求、失败映射、超时后执行槽保留与停止排空；通用 runtime/host 回归覆盖一次性通知和生命周期。

LLVM 18 格式与 Debug E2E 静态分析通过，日志 `phase6-quality-0/1.log`。
上述耗时是本次行为验收观测，不据此宣称性能改善。性能对照与完整质量分别记录于后续阶段。

### 最终复核补充：线程启动故障与晚到分配异常

双轴审查的 Standards 未发现生产规范违规，指出一个并发测试的休眠排序假设；Spec 指出线程启动失败路径仍可掩盖已启动线程的分配异常。
两项均已处理：普通并发不假定调度顺序；启动故障显式停止并加入线程后，先传播已记录分配异常，再传播启动异常。
测试可执行文件通过 `pthread_create` interposition 与 `dlsym(RTLD_NEXT)` 注入第二次 EAGAIN，且严格确认正常三线程求解实际调用两次。
拦截及 dl 链接只作用于 solver 测试，contract 和生产库没有该定义；未引入生产测试钩子。

- `launch-red.log`：同步进入首个工作线程后制造第二个启动失败，旧实现唯一失败为未传播 bad_alloc。
- `launch-green.log`：GCC 15 TSan 生命周期专项 4/4；`launch-repeat.log` 两个并发用例各重复五次通过。
- `launch-contract.log`：合同 7/7；`launch-format.log` 格式/差异检查通过；`launch-tidy.log` 三个实现单元静态分析通过，无新增抑制。
- `launch-audit.log` 记录差异、实际命令和符号边界；测试去除 sleep 排序，仍严格核对异常、所有回调结束及随后并行求解。
- 完整 Debug/Release、ASan/UBSan 与 TSan 求解全套另在最终验收记录，不把上述专项替代全套。

### 最终预算复核：线程启动状态

独立分配审计发现，`CurrentBytes` 已计入 704 B 求解对象，但未单列 7 份标准库线程启动堆状态（实测各 32 B）。
四个极小网格成功预算 3888/3976/4112/4272 B，实际堆、接管输入和对象同时存活量超出 200/184/96/72 B。
此前只比较堆峰与 B 会遗漏已计对象；红色记录 `thread-budget-owner-reconciliation.json` 与 `startup-budget-red-criterion.log` 保留。

现按实际启动调用值元组及两个指针预留当前 libstdc++ 经核对的启动 payload 上界，安全加乘后在启动前计入，join 后清零。
保留 std::thread、原分配时机、浮点及任务/合并顺序；默认额度、规模上限及失败分类不变。
该预留不是标准规定的布局，运行库升级须重验证，不以线程栈、分配器元数据或 RSS 解释遗漏。

- 新对象实测 712 B；Debug/Release 独立各四小网格及一个 256×4096 双阵元/8 线程场景，各重复三轮。
- 小网格 B=4152/4224/4272/4408 B，完整峰=4096/4168/4216/4352 B，余量各 56 B；7 份启动状态全部同步存活。
- 大网格最小 B=159422752 B，完整峰恰好相等；它由后处理峰主导，不能用其结论推断小网格安全。
- 全部 B−1 为工作容量失败，B/B+1 成功；记录完整、返回后存活分配归零。
- `startup-budget-independent-reconciliation.json` 与 public reconciliation 统一堆、输入和对象口径。
- Debug、Release、GCC 15 TSan 各六项专项通过，新回归 TSan 重复五轮；LLVM 18 格式、六个编译单元 tidy 通过，无新增抑制。
- 公开消费者仍只调用 Solve，不包含 Internal；私有对象 sizeof 仅由独立忽略诊断测量，未新增生产接口。

### 完整质量入口接线补充

两次 `verify.sh full` 的失败日志均保留：首次 Debug 73/74，组件包因验证期间文档变化而共享资产冲突；
冻结后 Debug/Release 各 74/74、依赖通过，但 tidy 全量选择遇到隔离 PCHIP 诊断未在主编译数据库的问题。
现隔离诊断真实按三个 TU 分别编译再链接，并记录实际命令、对象及输入摘要。
静态入口从已配置 CTest 的输出中核对完整成功、当前源摘要及每条实际编译记录后单独分析该诊断，
不猜测参数、不补造主数据库、不跳过诊断、不放宽消费者 Internal 门禁。
工具合同 20/20 与 Debug 隔离诊断 8/8、单独诊断 tidy 已通过，证据 `build/verification/diagnostic-integration-20261004-014051/`。
完整入口最后复验单独记录，以上失败不作为 full 通过。

### 声场完整整改：最终质量、数值与真实链路复验

Linux x86_64；实现 revision `92a9fff`，加入隔离诊断接线后的验收 HEAD `5b8ff25`。
证据为 `build/verification/acoustic-remediation-s1drpksg/`，本节记录实际运行，不代替后续性能验收。

- `./scripts/verify.sh full`：退出 0，`full-complete.log` 和 command/status JSON 保存起止及 revision。
  Debug/Release 各 74/74 默认 CTest，分别 411.95/164.33 秒；双配置直接、传递、实际头依赖及动态库门禁通过。
  LLVM 18 格式实际选择 265 个手写文件，Debug tidy 选择主库 145 个编译单元及隔离诊断 1 个单元；
  完整选择清单为 `final-quality-selection.json`。已有原核冗余初始化等提示级诊断保留，未加宽泛抑制。
- ASan/UBSan：最新实现构建 11 个目标并运行以下实际选择，11/11 通过，314.04 秒。
  `ASAN_OPTIONS=detect_leaks=1:strict_string_checks=1`、`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，
  `LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp`；仅使用已有精确抑制。

~~~bash
ctest --test-dir build/asan --output-on-failure --parallel 3 \
  -R '^(dcp_acoustic_(contract|solver|section_codec|preparation|sdk_core|sdk_transport|tl_executor|tl_end_to_end)_test|dcp_environment_reader_test|dcp_plugin_(runtime|host_lifecycle)_test)$'
ctest --test-dir build/tsan-acoustic --output-on-failure \
  -R '^dcp_acoustic_solver_test$'
~~~

- TSan 使用独立 GCC 15 构建、`-fsanitize=thread -fno-omit-frame-pointer`，未与 ASan 混用或添加抑制。
  求解器 35/35 内部用例通过，524.55 秒，含并发、取消、分配异常、启动失败及预算；
  ASan 的实际编译/测试命令和环境为 `final-asan-startup-commands.json`，TSan 为 `final-tsan-commands.json`；
  最新构建、测试及完整内部输出为 `final-*-startup-*`。
- Debug/Release 默认 CTest 的隔离 PCHIP 诊断各 8/8，实际源码三个 TU 分别编译并链接，
  ASan/UBSan、Eigen NaN 初始化及五种工作区污染覆盖已知有效读取集合；不宣称全程序未初始化读取检测。
  原 18 组冻结夹具不改。最新 Release archives 重链接公开 Solve 驱动后，72 原配置与 16 修复后 PCHIP 配置，
  共 88 份 JSON 与阶段 1 同名结果逐字节一致，见 `final-reference-startup/revision.json`。
- 实际运行 `ReplayOriginal.py --global-dir /home/ss/workspace/Global --output build/verification/acoustic-remediation-s1drpksg/original-replay-current`，
  核对 18 组 TL、6 组采样和 21 个观测值，记录 `original-replay-current.log`；原模板及期望未重录。

最新安装和正式进程产物另执行以下六个真实数据组合，均退出 0，无 skip；参数、数据尺寸与耗时
完整保存于 `final-real-results.json`，日志为 `final-<mode>-<topology>-real.log` 与 `final-<mode>-act-real.log`：

~~~bash
# mode 分别为 debug/release，topology 分别为 standalone/distributed。
python3 test/scripts/test_acoustic_sdk_install.py \
  --build-dir build/<mode> --mode <topology> --data-dir data
build/<mode>/test/acoustic/dcp_acoustic_tl_end_to_end_test \
  --gtest_also_run_disabled_tests \
  --gtest_filter=AcousticTlEndToEndTest.DISABLED_ReportsSdkWindowWithRealEnvironment
~~~

数据前提 `data/sp_1.nc` 和 `data/GEBCO_2026.nc` 实际存在且非空。安装消费者仅主头和 `dcp::acoustic`，
四进程路径使用正式 Master/Worker/独立插件，正常逆序退出；真实 ACT 为 5 方位、10 任务、窗口 4。
正式 E2E 的 PCHIP 后续请求、失败映射、超时真实槽、排空与一次完成通知仍通过。

`final-startup-compatibility-review.json` 复核 9 个公开头、v1 proto、24 个冻结夹具、9 个重放来源文件、
Engine 原始来源清单、VERSION 及 11 个登记源码与基线相同。完整重构建后 SDK 的两模式 SHA、
6 项导出（含版本标识）及 SONAME 再次核对相同，记录 `final-post-build-sdk-abi.json`。
相关七个源码/测试根没有空目录、零文件或旧实现引用清理候选；此前旧包装及状态袋已在阶段 2 删除。
真实数据、离线缓存、历史证据及无关文件保留。没有生产数据库原始快照，不声明生产库内容比较。

第一次 full 的共享资产冲突、第二次的隔离诊断数据库缺失及旧快照 tidy 主动中止记录均保留，
不计为通过；本节依据最后完整入口退出 0。aarch64 实机未覆盖，仍是该平台发布前的独立条件。


### 声场完整整改：阶段 7 完整成本验收

Linux x86_64，同一 GCC 15 Release 工具链；基线为 PCHIP 修复后 `6a5997f`，结构整改后为 `92a9fff`。完整质量接线 `5b8ff25` 不改变生产实现。正式证据目录 `build/verification/acoustic-remediation-s1drpksg/performance/formal-run-dmA3Pwn3/`。

- `RunFormal.sh <current-v3> <idle-background.json>` 实际退出 0，Solve、分配、SDK 各 48 项、两轮、每版本 2 热 + 7 实测，各 1728 条；默认容量 576 条，两版本各轮 46 成功、2 工作容量失败。容量失败不计为数值通过。
- 正式数值摘要无差异，记录分配全部 complete 且余额归零；192 个 SDK 进程组按启动 PID 关联、逆序正常退出。前后源码、矩阵、工具和产物门禁通过，3252 个正式背景窗口无违规。两既有服务按身份登记保留、单核 CPU 门槛 1%；不宣称完全隔离机器。
- 两项 Solve 双轮退化候选在 `diagnosis-run-44nfizcz/solve-confirmation/` 完成 72 条同规格独立确认，前后门禁通过。分别 +21.93%/−79.06%、−2.25%/+8.59%，方向不稳定；原正式负向记录不覆盖。SDK 无双轮超过 3% 退化候选。
- `RunPhaseDiagnostic.py --kind solve|sdk --output <新目录>` 实际各完成六项、60 条（36 稳态），每版本 2 热 + 3 实测。直接计时合同、转换、射线/线程、合并/阵列、TL/轴、准备、编解码、HTTP 阻塞、轮询、关联及汇总，实际次数、数值、背景、退出与前后门禁全部通过。标签嵌套与插件跨实例并行不相加成端到端成本；HTTP 阻塞包含远端等待，不称纯网络延迟。
- 便携导出门禁直接拒绝缺失/重复/额外样本、预热标记错误、身份变化和数值摘要篡改，并核对完整背景窗口、进程组/PID与阶段事件次数。`WriteAcceptanceReport.py --run <正式目录> --diagnosis <诊断摘要> --output docs/remediation` 退出 0，保留全部原始数据和工具源文。

[完整成本报告](remediation/acoustic-cost-2026-10.md)及[便携 JSON](remediation/acoustic-cost-2026-10.json)包含实际完整命令、输入/编译/产物摘要、逐轮七样本、中位数/范围/MAD/配对、分配、每进程峰值、吞吐、冷启动及阶段事件。本次没有稳定整体提速证据；结构整改不等同提速，没有恢复此前未达门槛的微优化。阶段插桩只覆盖所选六项，独立算法正确性仍由原核夹具和重放证明；其他硬件/aarch64 实机未覆盖。

文档及成本报告冻结后实际执行 `ctest --test-dir build/<mode> --output-on-failure -R '^dcp_scripts_component_packages_test$'`：Debug/Release 各明确选中并通过 1/1，分别 144.98/95.89 秒，冻结输入未变化。实际参数、输入摘要、结果和日志为本轮根目录的 `final-document-freeze.json`、`final-document-package-results.json` 与 `final-document-package-<mode>.log`。复验后仅补记本段结果及整改完成状态，未改生产实现或打包逻辑。

## 2026-10-04 全项目整改：S1 Codec

当前源码新增线格式预检及累计额度，v1 正常冻结帧保持兼容。Debug Codec/执行器/SDK 3/3、Release Codec 1/1、Debug 正式 E2E/安装 SDK/四进程 3/3 通过，改动 C++ 文件格式通过。约 1 MiB/524288 空底质消息探针 max RSS 为 13400 KiB；正式测试在描述初始化后断言解码请求分配峰值 <65536 字节。实际命令、退出码和日志保存在 `build/verification/project-remediation-20261004/s1-runs.json`；未以本阶段验证宣称其余 37 项完成。

2026-10 全项目整改 S3 当前验收：Debug 声学/环境 13/13、Release 受影响 7/7、环境 TSan 11 用例；18 组冻结夹具的 1/2/4/8 线程矩阵最大 TL 差异 0.0000153 dB（门限 0.01 dB）。同址相干阵列独立叠加公式与五种插值恒定声速性质通过；重复列 C API 实测 2→1。证据与未覆盖范围见 [整改计划](remediation/project-remediation-2026-10.md)。

## 2026-10-05 设计简化整改验证

本轮实际运行 `./scripts/verify.sh full` 最终退出 0：Debug/Release 各 77/77 全量测试，含安装 SDK
独立消费者及正式进程 E2E；两模式依赖隔离、全量手写文件格式和 Debug tidy 通过，包含隔离 PCHIP
诊断。一次旧测试调用接口和一次 optional 守卫修复后重新完成入口，前次失败日志不计为通过。
证据根为 `build/verification/design-simplification-20261005/`，最终日志 `full-verification-pass.log`。

既有 ASan/UBSan 配置构建相关目标，启用 LSan 后 6/6：Worker TaskService、PluginDirectory、
PluginService、PluginExecution、WorkerAppLifecycle 和 StandaloneAppLifecycle。仅沿用既有
`test/sanitizers/BrpcLeak.supp`，未新增抑制；`asan-build.log`、`asan-tests.log` 保留实际结果。

成本使用本轮 `before/` 和 `after-v3/` 隔离 Release；最终源码快照为 `after-v4/`，仅补齐正式路由
性能消费者的展示名称，生产源码、产物及编译条件与主矩阵一致。该消费者格式、编译、Debug tidy
定向复验通过；其余已通过的全量质量范围保持有效。公开头、Proto 和数据库 Schema 未变。

四项固定 48 组合两轮交错矩阵共 5760 条完成：时间/分配/SDK 各 1728 条，默认容量 576 条。
数值摘要一致，分配完整且余额零，默认容量每版本每轮 46 成功/2 拒绝；SDK 864 个进程正常退出。
两次完整补充矩阵各 378 条，退化独立复现 468+288 条、追加 SDK 72 条；采样与构建/测试分时执行。
工具门禁 12/12、采样等待 10/10、产物复用正反路径 2/2 通过，失败和原始慢样本均保留。

**D6 成本未验收**：SDK 进程 VmHWM 出现显著新增峰值，部分复现反向，但所有新增峰值尚未完整归因；
不能把部分反向结果当作通过。未证明 Solve/SDK 稳定整体提速，不宣称进程峰值改善。最大 4096 描述报告
的分配次数与 payload 峰值重复减少约 20.0%/27.5%。完整逐组合原值、范围、MAD、配对、启动与进程峰值
见 `build/verification/design-simplification-20261005/cost-report.md` 和 `final-evidence.json`。
实际命令、接口迁移及剩余峰值归因工作见[设计简化整改记录](remediation/project-remediation-2026-10.md)。
未覆盖 aarch64 实机或生产部署；后续按用户授权分阶段提交，未推送、部署或发布。

## 2026-10-06 声学 SDK 3.0 职责迁移

本轮实现声学 SDK 3.0 请求和安装合同，直接删除旧请求接口及临时转换；HTTP v2、声学 protobuf v1
及既有线格式枚举值保持。源配置由 variant 派生模式，共享环境选择不含布局，Reader 的数据规格、
元数据读取、实际时间索引和缓存身份仍显式保留布局。

业务计划、环境准备、物理结果检查和数值合成已移入 `src/modules/acoustic/`。SDK 维护一次计算的
计划、任务身份、窗口、期限、槽位、预算及完成权；插件调用正式求解器。修改填补、观测或平均规则
的实现入口位于声学业务模块。纯准备测试不再编码或求解，跨模块断言迁入准备集成测试。
`Poll` 返回完整快照后由会话更新状态；结果过期和下载失败保留 `Succeeded`，解析失败不半更新。

以下命令从 `/home/ss/workspace/dcp` 实际运行，当前平台为 Linux x86_64：

~~~bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --suite acoustic --suite environment
./scripts/run_tests.sh debug --regex '^dcp_(master|worker)_core_test$'
./scripts/run_tests.sh debug --suite scripts --regex target_dependencies
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug

./scripts/build.sh release
./scripts/run_tests.sh release --suite acoustic --suite environment
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
git diff --check
~~~

- Debug/Release 声学和环境各 16/16 通过，日志为 `build/acoustic-debug-final.log` 和
  `build/acoustic-release-tests.log`。包括既有数值夹具、求解选项和线程矩阵、三种模式、准备、Codec、
  SDK 状态及正式链。Debug Master/Worker core 2/2，见 `build/acoustic-core-tests.log`。
- 依赖门禁脚本测试 22 个用例通过，对应 CTest 1/1；最后记录为
  `build/acoustic-gate-delivery-tests.log`。生产 Debug/Release 门禁均退出 0，见
  `build/acoustic-gate-final-debug.log`、`build/acoustic-gate-final-release.log`。
  门禁覆盖直接及传递链接、别名、直接库路径、实际头闭包和缺少有效依赖证据的拒绝路径，保留合法依赖正例。
- 完整测试后的会话、合成和时间索引补充修改分别重验相关选择，未复用受影响的旧通过结果。
  最终时间索引及共享夹具修改后，两模式准备、SDK transport、环境、安装消费者及 E2E 各 7/7，
  见 `build/acoustic-time-debug.log`、`build/acoustic-time-release.log`。
  合成、Codec、SDK core 的最后 3/3 见 `build/acoustic-composition-debug.log`、
  `build/acoustic-composition-release.log`；正式主产物两模式重新构建完成。
- 安装消费者覆盖 standalone 与 distributed 正式进程链、CMake 查找版本 3、拒绝版本 2、
  `libdcp_acoustic.so.3`、`DCP_ACOUSTIC_3`、独立公共头编译及只安装共享环境选择头。
  两模式最后消费者选择已通过，见 `build/acoustic-debug-consumers-final.log`、
  `build/acoustic-release-consumers-final.log`；上述时间索引复验再次覆盖安装消费者。

LLVM 18 质量检查只选择本轮涉及的现存手写文件：最终 44 个格式检查通过，记录为
`build/acoustic-format-final.log`；选择清单为 `build/debug/AcousticV3QualitySelection.json`。
受影响 32 个编译单元执行 tidy，初轮阻断的 optional 访问修复后复验通过；后续合成、环境及共享夹具
消费者分别定向复验。实际诊断和修复日志为 `build/acoustic-quality.log`、
`build/acoustic-quality-repair.log`、`build/acoustic-quality-composition.log`、
`build/acoustic-time-tidy.log`、`build/acoustic-fixture-tidy.log`。已有提示级诊断保留，
未全局关闭告警或扩大抑制；删除文件不作为检查输入。

专项 ASan/UBSan 复用独立 `build/asan`，按本轮目标重新配置和构建，最后 9/9 通过，4.29 秒：

~~~bash
cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/home/ss/workspace/dcp/build/debug/conan_toolchain.cmake \
  -DDCP_USE_CONAN=ON -DBUILD_TESTING=ON -DDCP_ENABLE_CLANG_TIDY=OFF \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DDCP_ACOUSTIC_SANITIZERS=OFF
cmake --build build/asan --parallel 4 --target \
  dcp_acoustic_calculation_plan_test dcp_acoustic_field_composition_test \
  dcp_acoustic_contract_test dcp_acoustic_preparation_test \
  dcp_acoustic_preparation_integration_test dcp_acoustic_section_codec_test \
  dcp_acoustic_sdk_core_test dcp_acoustic_sdk_transport_test dcp_environment_reader_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1 \
ctest --test-dir build/asan --output-on-failure \
  -R '^dcp_(acoustic_(calculation_plan|field_composition|contract|preparation|preparation_integration|section_codec|sdk_core|sdk_transport)|environment_reader)_test$'
~~~

最后构建和测试记录为 `build/acoustic-asan-time-build.log`、`build/acoustic-asan-time-final.log`。
保留泄漏检测和错误即停，仅沿用既有 `BrpcLeak.supp` 精确抑制。本轮未运行全工程 TSan。

真实数据另显式运行以下两项，各 1/1 通过、无 skip，记录为 `build/acoustic-real-environment.log`、
`build/acoustic-real-sampling.log`：

~~~bash
build/debug/test/environment/dcp_environment_reader_test \
  --gtest_filter=EnvironmentReaderTest.InspectsAndReadsLocalWindowsFromFourRepositoryDatasets
build/debug/test/acoustic/dcp_acoustic_preparation_test \
  --gtest_filter=AcousticPreparationTest.GeographicSamplesMatchOriginalSourceOnTwoRealIndependentGrids
~~~

前者覆盖四布局真实文件局部读取；后者核对两独立真实栅格的六组采样期望。合成夹具和原核数值期望
未重录。非零 WOA 时间索引及同文件、同变量、不同 WOA 布局的缓存隔离另由生成数据回归固定。
未运行默认禁用的 `DISABLED_ReportsSdkWindowWithRealEnvironment` 和
`DISABLED_ReportsIndependentDeclaredCapacityProfilesThroughFormalBinaryChain` 容量/峰值专项，
不宣称本轮性能、RSS 或完整真实数据容量验收；aarch64 实机及生产部署未覆盖。

初轮构建、夹具和 tidy 的失败记录保留，不计为通过；本文依据修复后的完整选择及后续受影响复验。
最终格式、两模式实际依赖门禁和 `git diff --check` 退出 0。用户原有文档、真实数据和离线缓存改动保留；
实现验收后按授权分阶段提交接口与职责迁移、依赖与安装门禁及本验证记录；未推送、部署或发布。


## 2026-10-07：Platform 4.0 功能迁移的基础行为验证

本轮未完成完整 4.0 整改。新增统一节点入口仍使用 HTTP v2/RPC v3；v4 值合同与
TaskTree、Workflow/Call 运行时已实现并验证，正式子调用 RPC/宿主、引用数据、声学
整链和新交付组件仍待完成。阶段和具体待办见
[实施记录](remediation/platform-4.0-functional.md)。此前完成记录不能作为新链完成证据。

| 实际验证 | 结果与边界 |
|---|---|
| `./scripts/build.sh debug` | 通过，包含新增 dcp_platform；尚未执行 Release/新组件包验收 |
| `./scripts/run_tests.sh debug --suite common --suite platform --suite plugin --xml` | 23/23；包含真实本地/远程根计算派发和工作流拥有端口测试，后者不是生产子调用 RPC |
| `./scripts/run_tests.sh debug --suite acoustic --xml` | 15/15，114.15 秒；保留旧科学数值、分布式和 SDK 行为 |
| Master/Worker/脚本相关扩展选择 | 初次 26/27；module 清单漏加 platform 已修复，失败目标单独复验通过 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 通过；新增 Platform 禁用旧 App/业务实现、TaskTree 禁用 RPC/同步依赖 |
| 守卫脚本回归 | `python3 test/scripts/test_target_dependencies.py` 23 个用例通过 |
| format、tidy、`git diff --check` | 修改文件 format 通过；所选编译单元 tidy 初次的 optional 阻断修复后通过；复杂度及必要拥有型参数提示未扩大整改 |
| ASan/UBSan | 新 v4 codec、TaskTree、Platform、Compute/Workflow 五目标 5/5；随后批量结果总预算新增，workflow 单目标重新验证通过 |

内存检查复用现有 `build/asan` 的 address/undefined 配置及
`test/sanitizers/BrpcLeak.supp`，没有新增抑制。最终工作流测试覆盖 activity=1 的嵌套、
内联与乱序完成、类型化 codec、输入/单结果/结果总预算、会话耗尽、锁外停止查询、
根停止/期限、真实计算继续标记、延迟回调和完成尾部。

没有执行新链 TSan、完整 verify.sh full、4.0 安装产物端到端或新声学请求契约验收；
也没有进行部署、发布或自动提交。

## 2026-10-07：审查修复及阶段提交验证

本轮将既有基础按公共合同、Compute、Workflow、统一节点四个阶段提交，原有用户的
AGENTS.md、docs/README.md、数据、缓存和可理解性审查文件保留未提交。
具体范围及前三个提交见 [实施记录](remediation/platform-4.0-functional.md)。

Compute 的隔离子进程测试先复现停止查询异常造成 SIGABRT，再验证标准与非标准异常
交付失败后仍能处理下一请求，Stop 后实际容量归零。Workflow 回归先复现根/集合输入
分别校验导致超额，再验证统一预留、并发父会话、超时后回调捕获仍占预算。
复审发现的恢复排队终止路径，也先复现取消未执行及 executionMayContinue=false，
修复后验证其正确取消和未退出事实。公开接口统一为 Call 单次/集合重载及唯一 CallPort。

| 实际命令/范围 | 结果 |
|---|---|
| `./scripts/run_tests.sh debug --xml` | 84/84，323.87 秒；含现有安装/分布式/数值链 |
| Release common/plugin/platform 选择 | 初次旧 CTest 快照选中已有 19 个并通过；配置后补选 v4_codec/workflow_runtime/platform 四个新目标 4/4，共覆盖相关 23 个目标 |
| ASan/UBSan runtime/workflow | 2/2，2.04 秒；复用已有 BrpcLeak.supp，未新增抑制 |
| 所选文件 format/tidy、差异检查 | 通过；复杂度和必要拥有型参数仍有提示级诊断 |
| Debug 实际依赖守卫 | 通过，包括新增 Platform 和 TaskTree |

Workflow 的输入预留排空不能证明零字节子调用与所有 RPC 尾部结束；正式客户端拥有者
仍须独立排空。完整 4.0 生产接线、旧产物移除、数据引用、声学迁移和 Release 全量
验收尚未完成；上述通过不能作为它们的完成证据。本轮仅本地提交，没有部署或发布。


## 2026-10-07：M1正式Workflow→Compute链

`./scripts/build.sh debug`通过；`./scripts/run_tests.sh debug --xml`87/87，363.04秒。
当前三种M1独立进程拓扑均验证[1,2,3]→[2,4,6]→12及真实回执；同实例activity=1，
跨插件和一个control+两个execution均经正式Call/RPC执行。还验证Public过滤、Internal根提交拒绝、
伪造/关闭scope拒绝，以及Compute挂起时同scope重送被两层拒绝。

ASan/UBSan专项8/8，7.36秒，覆盖Compute/Workflow/宿主、任务协调/任务RPC和M1三拓扑；
只复用现有BrpcLeak.supp，没有新增抑制。当前60个改动源码format通过。
所选生产编译单元tidy初次的唯一optional访问阻断已修复，该单元复验通过；其余选定单元通过，
提示级复杂度/必要拥有型参数未作机械拆分。全改动GTest源码的较宽tidy探索不作为通过结论，
包含现有及新增GTest宏展开的复杂度和历史命名提示；未修改全局-Werror或扩大到旧测试规范清理。
Debug依赖守卫通过，证明平台不链接算法/SDK、核心不含RPC/同步，fixture不安装。

边界：没有新链TSan、多机器实机或完整4.0最终Release/安装交付结论；VERSION仍为3.0.0，
声学完整请求、DataRef、整树取消及最终旧产物删除仍是后续工作。详细行为和阶段提交见
[实施记录](remediation/platform-4.0-functional.md)。

Release新链专项6/6，2.12秒：M1三真实拓扑、任务协调、任务RPC及Workflow；
不包含Release全量科学/最终4.0安装验收。


## 2026-10-10：contracts/data 职责整改与 RPC v6

当前代码删除公共 PluginDescriptor，将插件定义/启用规则归插件框架，将发布记录/目录准入归 Platform。
公共合同只维护共享值及基础校验；ExecutionRequest 不包含任务身份，调用申请、子来源、绑定执行和授权元数据
分别表达。执行器返回 ExecutorOutcome 候选，由 PluginRuntime 建立正式输出与回执。
惰性结果消费返回回执/失败摘要，避免伪造空载荷成功结果。

数据发布直接返回长度与摘要，不借读取额度。普通读取仅归还租约；消费权通过随机凭证显式移动，
输入/子结果完整校验及最终文件原子发布后才确认撤销发布权，既有读取租约继续存活。
确认失败不改写已成立的成功，数据客户端记录 consumptionFailures，期限负责最终回收。
公共/内部 RPC、探针与打包元数据同步为 v6，HTTP v3、声学 protobuf v1、Model ABI 和数据库 Schema 保持。

证据目录：`build/verification/contracts-data-v6/`。所有网络/进程测试在允许本地监听的环境执行；
沙箱 EPERM、空选择、初次构建失败和旧二进制结果不计为通过。

| 命令与范围 | 实际结果及证据 |
|---|---|
| `./scripts/build.sh debug`、`./scripts/build.sh release` | 生产程序及消费者编译通过；`debug-build.log`、`release-build.log` |
| `./scripts/run_tests.sh debug -- --parallel 4` | 全量 107 项，105 通过；Model 与生命周期旧夹具修正后通过 2/2 专项复验；`debug-final.log`、`debug-recheck.log` |
| `./scripts/run_tests.sh release -- --parallel 4` | 全量 107 项，106 通过；精确合同缺失的控制夹具修正后，Model 与生命周期通过 2/2 专项复验；`release-tests.log`、`release-recheck.log` |
| 两模式 `run_tests.sh <mode> --regex` 精确选择 Model 与节点生命周期 | 真实 Model 进程、一次执行权、准确绑定、实例替换、控制面满载、停止与响应尾部复验；Model 测试使用 RUN_SERIAL 约束独立进程验证资源竞争 |
| 消费确认失败新增回归 | Debug/Release/ASan 的数据 RPC 目标分别 1/1 通过（目标内 9 个行为用例），确认失败保留成功字节、发布权与期限回收；`consumption-<mode>-tests.log` |
| 两模式 `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 禁链、实际头闭包、独立纯值消费者链接通过；`debug-dependencies.log`、`release-dependencies.log` |
| LLVM 18 格式及 `git diff --check` | 本次修改的 187 个手写文件通过，清单为 `formatted-files.txt` |
| `python3 scripts/verify.py tidy` 显式选择 14 个实现单元 | 冻结源码后复验通过；范围为 contracts、data、codec、Runtime/子数据、工作流、任务协调与节点目录；`tidy-final.log`。提示级复杂度/必要拥有参数保留，未添加抑制 |
| ASan/UBSan 19 项专项 | 19/19 通过，18.78 秒；数据存储/读取、Compute/Workflow/PluginRuntime、任务协调、数据 RPC、PlatformApp，以及三种 M1/数据/取消/嵌套独立进程拓扑；`asan-build.log`、`asan-probe-build.log`、`asan-final.log` |

ASan/UBSan 复用 `build/asan` 的 `-fsanitize=address,undefined -fno-omit-frame-pointer`，
保留 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，仅使用既有 `test/sanitizers/BrpcLeak.supp`。
初轮 12 个进程拓扑调用到了未重建的旧探针，不能作为内存检查结论；重建 v6 探针后同一 19 项复验全部通过。
初轮 tidy 的阻断输出保留，最终使用 `verify.py` 的实际 GCC 标准库定位参数并在源码冻结后复验，未修改全局告警规则。

边界：两种模式均执行完整回归并对失败项修正复验，未宣称某一次全量运行直接达到 107/107。
未覆盖全仓 tidy、完整 TSan、ARM 实机、多机器和新容器重建。组件安装仅在测试临时目录进行；没有部署或发布。

## 2026-10-12 任务载荷与正式根/子交付检查点

正式根与子调用已使用有界流，子结果由父插件拥有，文件仅在父 activity 消费。
这是旧接口删除和 RPC v8 协调升级前的检查点，不是整套重构完成记录。
证据：`build/task-payload-refactor/`；完整行为与未完成项见 [重构方案](DCP_1011_任务载荷与执行交付重构方案.md)。

- `./scripts/build.sh debug` 与 `./scripts/run_tests.sh debug -- --parallel 3`：110/110，212.03 秒，`workflow-production-all.log`。
- 六个专项各十轮通过，包含同实例/跨插件/远程大结果：`workflow-production-repeat.log`。
- 五个涉及实现单元 LLVM18 tidy 无阻断：`workflow-native-tidy-first.log`。
- ASan/UBSan/泄漏专项十八目标初次 17/18；回调构造回滚整改后协调目标复验通过，`workflow-native-asan-tests.log`、`workflow-completion-asan-tests.log`。
- 未覆盖本阶段 Release、完整 TSan、ARM 实机或多机实网；未部署、发布或提交。


## 2026-10-17：直接交付与容量驱动调度验收

实现提交 `5e1e98bb`，基线 `408a6242`，计划提交 `4d63c964`。不把旧阶段的结果作为本轮通过证据。

| 检查 | 本轮命令与范围 | 结果 |
|---|---|---|
| Debug 生产构建 | `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` | 通过 |
| Debug 消费者 | `./scripts/run_tests.py debug --suite infra --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | 95目标首轮86通过，9失败；具体修复及复验见下文 |
| Debug 修复复验 | 正式入口按正则选择 multi_node_e2e、model_process、application_end_to_end、execution_instance、execution_outcome_flow、node_control_rpc、node_session、execution_lifecycle、nested_cross_plugin 九个目标 | 9/9通过，36.29秒 |
| Release 生产构建 | `DCP_BUILD_JOBS=4 ./scripts/build.sh release` | 通过 |
| Release 消费者 | `./scripts/run_tests.py release --suite infra --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3` | 95/95通过，54.06秒；含正式Model、声学、combined与分离节点链 |
| 脚本合同 | `./scripts/run_tests.py debug --suite scripts --regex '^dcp_scripts_(proto_generation|target_dependencies)_test$' -- --parallel 2` | 2/2通过，0.23秒 |
| 实际依赖 | `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`，及同命令 `build/release` | 两配置通过，含生产禁链、实际头文件、独立测试链接与动态库 |
| 格式 | LLVM18 `clang-format-18 --dry-run --Werror`，实际修改且仍存在的73个手写C++文件 | 通过；明确排除用户已有 `ExecutionCall.h` 改动 |
| 静态分析 | `python3 scripts/verify.py tidy --mode debug src/platform/job/JobExecutor.cpp src/platform/job/TaskCoordinator.cpp src/platform/node/NodeDirectory.cpp src/platform/execution/NodeExecutionRpc.cpp src/plugins/framework/execution/PluginTaskDelivery.cpp src/transport/TaskStream.cpp` | 通过，未降低项目检查；提示级复杂度、值参数复制等已检查，未为指标机械拆分；流中既有StreamClose返回值提示不作为新的成功证据 |
| diff | `git diff --check` 与提交前 `git diff --cached --check` | 通过 |

为限制本机编译峰值，消费者先从当前CTest JSON目录和 `scripts/run_tests.py::select_tests` 取得目标，以 `cmake --build ... --parallel 4 --target ...` 预构建，再执行正式测试入口；没有维护另一份固定目标清单或跳过命中测试。

定向Sanitizer复用 `build/fast-acoustic-asan` 的ASan/UBSan配置，以 `cmake --build ... --parallel 2 --target ...` 构建后执行：

```bash
LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2   -R '^(dcp_plugin_task_delivery_test|dcp_transport_direct_delivery_stream_test|dcp_platform_job_task_coordinator_test|dcp_platform_job_executor_test|dcp_plugin_workflow_runtime_test|dcp_transport_task_stream_test|dcp_platform_execution_instance_test|dcp_platform_execution_outcome_flow_test)$'
```

8/8通过，7.92秒。只使用仓库既有brpc泄漏抑制，不关闭DCP检查；未重新插桩的Conan依赖不属于覆盖范围。

本轮具体发现并修复：

- 交付失败后重复取消同一流会在RPC错误回复前关闭上游；删除重复取消，主动取消仍由任务账本统一发出。
- 同端口插件换代需要按实例设置brpc connection_group，单独新建Channel不足以隔离底层池连接；不以重试计算恢复。
- 探测测试补实际计算容量；Model桥接夹具接入正式有界JobExecutor，暂满调用等待释放后成功。
- 多节点测试退出旧进程后预留同端口使用SO_REUSEADDR；M1集合优先传播原始失败，避免次生兄弟取消掩盖深度错误。
- 早期一次接收/关闭段错误未取得确定栈；统一刷新二进制后专属测试通过，最终ASan/UBSan与Release消费者全部通过，不将未复现当成已定位根因。

边界：当前检查覆盖上述模块与脚本合同，未运行全量安装/部署、全部性能探针或跨机压测；未修改用户静态数据库，不停止已有 `/opt/dcp` 服务，不推送或发布。等待队列按数量/字节有界；根记录与执行容量分开；子调用计算暂满等待，会话/记录硬满明确失败。调度基于真实配置和未归还预留，不声称采集远端瞬时CPU负载。

公共及内部继续使用现有v12包名，删除旧Fetch接口并新增直接ExecuteTask，组件必须整套更新。自动审批拒绝额外v13迁移及修改AGENTS.md，两者未执行；现行设计已同步 architecture/reference 和模块README。


## 2026-10-23：contracts 合同与实现整改

本次基于 `45aa35b5` 加原有工作区改动，完成失败构造与回执上限、活动许可失败类型、版本规则测试，
以及查询、身份构造、头依赖、判等和启用项去重的局部实现优化。
HTTP v4/RPC v13、Model ABI、正文所有权和执行生命周期语义保持；实施验证阶段未执行提交、部署或发布。
完整范围、基线摘要、性能取舍及实际命令见 [整改记录](remediation/contracts-remediation-2026-10-22.md)。
证据目录为 `build/verification/contracts-remediation-20261022/`。

| 实际命令与范围 | 结果 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug` 及 `release` | 两模式生产构建通过；最后字符串修正后另用 `cmake --build build/<mode> --parallel 2` 增量编译并重链三个程序通过 |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py <mode> --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 2` | Debug/Release 各 93/93；含编译 251.98/426.05 秒，CTest 110.40/100.30 秒；`*-six-suites.json/log` |
| 静态诊断修正后的合同、节点许可、客户端、统一执行和脚本守卫复验 | 两模式各 7/7；`*-affected-recheck.json/log`。41 个架构脚本合同用例通过 |
| 长类型构造微基准修正后的合同、Model 与身份解析复验 | 两模式各 8/8；`*-identity-recheck.json/log` |
| Codec 测试静态诊断修正后的定向复验 | 两模式各 1/1；`*-codec-recheck.json/log` |
| `python3 scripts/verify.py format <22个本轮手写文件>`；限定差异检查 | 通过；`format-final.json/log`、`diff-check-final.log` |
| `python3 scripts/verify.py tidy --mode release <17个相关编译单元>`，另补查 Codec 测试单元 | 合计 18 单元。首轮有 24 处阻断；局部修正后 6 单元通过，另补查 Codec 测试单元修正同类 24 处诊断后复验通过，最后字符串单单元再次通过。`tidy*.json/log`、`identity-tidy.json/log`、`codec-include-tidy*.json/log`；提示级诊断保留 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | Debug/Release 实际头闭包、核心测试链接、动态库与生产禁链通过；`*-dependencies-final.json/log` |
| `python3 build/verification/contracts-remediation-20261022/benchmark/run_benchmark.py --mode compare` | 38场景指纹一致；双方2预热、7轮交错测量；`benchmark/comparison.json/md` |

新失败码及回执边界先在原实现产生两项失败，再由同一目标验证修复；新版本目标注册后明确重选合同集合，
不把首次只选择旧两目标算作版本测试通过。网络测试在独立 user/network 命名空间启用 loopback 后撤销 capabilities，
没有占用或停止既有服务。

最终微基准：64项末项命中 281.20→151.91 ns；有效广告分配128→64次；长类型身份分配3→1次、
耗时67.30→48.96 ns。保留的代价包括64项不存在操作145.26→298.73 ns、未启用281.82→307.43 ns及
全零ID拒绝49.20→64.38 ns。首轮逐字符追加的长类型退化已修正，旧候选证据保留在 `comparison-initial.*`。
这是局部函数及分配对照，不代表全面或端到端性能改善；完整范围与测量噪声见基准报告。

未执行全仓测试、Sanitizer、TSan、ARM实机或部署验证。首次回归失败和首次静态阻断日志保留，
不以随后通过覆盖历史失败，也不把用户原有改动归为本轮整改。


## 2026-10-23：node 模块功能与实现整改

实施基线 `26518bf2` 加冻结的原有工作区，完成发现合同顺序、确定性准入失败聚合、会话实际清理尾部、
登记异常清理复核、接收失败计费，以及报告准备/快照物化/局部借用/头依赖优化。
保留并行任务的共享报告与 MemoryBudget，不将这些已有改动重复归因。本轮新增18项正式回归，扩充1项既有测试。
完整问题、改法、兼容边界和性能代价见 [整改记录](remediation/node-remediation-2026-10-23.md)。
独立证据：`build/verification/node-remediation-20261023/run-01/`。

| 命令与覆盖 | 最终结果 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh <mode>` | Debug/Release 均通过；`debug-build-deps-recheck.*`、`release-build-recheck.*` |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py <mode> --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 2` | Debug/Release 各94/94，无跳过；CTest 121.43/112.28秒，含构建164.69/136.75秒；`debug-six-suites-delivery.*`、`release-six-suites-cgroup.*` |
| 正式入口 node 七目标；冻结原实现的两项正式缺口测试 | 两模式各7/7；N01/N02 在原实现0/2、当前2/2，`directory-formal-red/` |
| LLVM18 format/tidy、限定 `git diff --check` | 20个本轮C++文件格式通过；15个相关编译单元经修正/最终变动复查后无阻断；`format-final.*`、`tidy*.json/log`、`diff-check-final.log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 两模式实际头依赖、独立链接与生产禁链通过；`release-dependencies-final.*`、`debug-dependencies-recheck.*` |
| 正式目录 ASan/UBSan；独立真实 NodeSession/std 消费者 TSan、ASan/UBSan | 目录1/1；会话两配置各四组行为通过，无抑制、泄漏检查启用；`directory-asan.json`、`sanitizers/`。std消费者不链接brpc/bthread |
| 微基准、分块算长与接收扩容独立探针 | 59场景指纹一致，2预热+5轮交错；转换N、子消息算长2N、每块整块算长2次；4096项/32块为初始分配1次+扩容5次，三阶段全字段指纹相同；`benchmark/`、`chunk-probe/`、`receive-growth-probe/` |

系统测试通过仓库已有 cgroup 封装创建本次独占 UUID 子树，以普通用户运行；网络命名空间另行隔离，未停止既有服务。
首次缺少委派环境的23项跳过、Release工具启动失败、并行构建期间脚本读取失败、RPC测试私有API编译失败及静态阻断均保留。
Debug首次依赖记录有6个生成对象为零头依赖，保存诊断后仅重建这些对象，最终检查通过，未清理源文件。

Debug首次集合有一项 InstanceMismatch 固定 `execution_may_continue=true` 的断言失败；
相关客户端与夹具相对基线未修改，源码允许真实 Drained 先到后收口为 false。相同环境全目标连续10轮和最终集合通过，
但未取得当次时序跟踪，因此保留为范围外P2偶发测试风险；建议单独固定夹具真实退出顺序，不放宽生产事实规则。

局部分配例：4096×64发现9→3、报告282673→274445，八插件稳定快照8→1，长身份快照48→17。
保留代价：单操作发现约49.00→51.20ns，四版本128×64报告中位约+11.8%；完整分布见基准报告。
主机负载及频率未固定，前段可能与只读依赖检查重叠，不将小幅耗时差或分配下降外推成全面性能承诺。
未运行全仓脚本集合、全服务TSan、ARM或跨机实网；未提交、部署或发布。


## 2026-10-23：声学单进程八任务并发与默认命名

新安装的声学配置和运维名称改为 acoustic，不追加 _node、UUID 或端点摘要；已有安装配置不自动改名或搬运数据。
max_running 默认 8（允许 1–8），统一决定任务活动容量和共享求解池大小，执行节点默认活动上限同步为 8。
旧 solver_threads 和请求 NumThreads 兼容忽略；工作块总数由声线参数确定，按有界轮次共享 FIFO 池，
不再用全程独占锁串行化请求。小任务减少每轮工作项；单线程数值保持精确检查，并行沿用既有 1e-3 dB 容差。
宿主启动保护全部并发工作包络，声学模板 H=4 GiB/M=3 GiB；旧额度不足时降低 max_running 或显式调整 H/M。

本轮所有命令在主工作区执行。初始 Git 状态为空；没有提交、部署或修改宿主 /opt/dcp。
证据位于 build/verification/acoustic-concurrency/；临时正式进程使用独立 systemd 用户单元的 memory 委派。

| 实际验证 | 结果与边界 |
|---|---|
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py release --regex ... -- --parallel 1 --no-tests=error`，完整选择见 consumers.log | 16 个消费者目标退出 0，覆盖声学核心/池/执行器/HTTP消费者、安装/看门狗/输出/部署、Plugin Runtime/Host/配置、Model 和 Platform 配置；初次 Model 内部用例缺委派跳过，以下独立真实复验关闭该缺口 |
| 同一正式入口精确选择 dcp_model_process_test，独立 memory 委派 | 1/1，8.39 秒，实际启动 Model 进程；model.log |
| 正式入口精确选择三个 dcp_fast_acoustic_http_*_test | combined/control_execution/multi_node 3/3，41.46 秒，真实通信、取消恢复、输入原文快照及受管/cgroup 内存检查；http.log |
| 正式入口精确选择 dcp_scripts_component_packages_test | 1/1，106.69 秒，真实打包、临时安装、启停、Model 导入及卸载；保持 ss 身份，在独立用户/网络命名空间启动回环网络；package-usernet.log |
| 独立 build/acoustic-tsan：Release Conan 工具链，`-fsanitize=thread -fno-omit-frame-pointer`；核心和池专项 | 2/2，1.10 秒，halt_on_error=1；没有插桩完整 brpc/插件宿主；tsan-build.log、tsan-tests.log |
| 最后队列容量保持原值及格式调整后，正式入口复验声学三目标和实例装配 | 4/4，0.27 秒；final.log。其余已通过检查没有因无关格式调整重复执行 |
| `python3 scripts/verify.py format <本轮11个手写C++文件>`、修改的 Python AST、两个 Postman JSON 集合及有效请求正文检查 | 通过；外部原核仅格式化修改的 runField 区域，不重排全文件；非法请求测试夹具保留 |
| `python3 scripts/verify.py tidy --mode release`，声学入口/执行器、实例装配及三个回归单元 | 退出 0，无阻断；保留提示级复杂度诊断，无新增抑制；tidy.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release`、`git diff --check` | 最终通过。首次依赖守卫缺九个独立核心测试产物，补齐后通过；dependencies.log、dependencies-final.log |

新增回归验证八个实际执行同时进入业务、各自保留工作内存并最终退额、旧 NumThreads 无论类型均不影响线程选择，
以及单线程池中的长求解在声线批次之间让出工作线程。现有物理非法、容量、取消、异常、阶段收缩与资源排空回归保留。
首次专项中两处旧平台默认值断言仍为 4，已同步为 8 并精确复验通过；没有修改行为断言来掩盖执行失败。
全量包首轮因宿主 8720 已占用而失败；第二轮 root 映射触发不可用的系统服务查询，均保留原日志，
最终保留 ss UID 的独立网络空间完成原测试，未停用本机服务、修改端口断言或跳过安装场景。
未跑全仓完整套件、ARM 实机、完整宿主 TSan 或最大输入吞吐/RSS 压测；不把回归通过当作性能承诺。

## 2026-10-23：插件自主并发准入与统一 RPC 版本来源

实施明细、实际命令及全部失败处理见 [整改记录](remediation/plugin-local-admission-2026-10-23.md)。
本轮保留已有声学八并发、自动分块、默认命名和 H/M 修改，不提交或部署。

- 正式宿主统一使用本地 RuntimeActivity；初始执行和子调用恢复共享 max_running，完成捕获实际退出后归还。
  Platform 删除活动上限/账本及三个 RPC；Claim、绑定/投递确认、取消和 Returned/Drained 保留，预取独立为 8。
- RPC v14 的唯一版本定义是 cmake/DcpRpcVersion.cmake；九份 Proto 模板、C++ 稳定别名与元数据自动一致，
  内部协议/目标去掉版本后缀；注入旧登记服务名在接入阶段失败。HTTP 两个活动指标删除，数据库格式不变。
- 完整 Release 选择 122 项：118 项通过，四项失败随后全部定位/修复并复测；三项为模板夹具/清单，
  一项为已接收业务错误被父 Drained 改写执行事实。最终相关发布、任务交付、错误传播、combined 生命周期 4/4。
- 正式双插件闸门证明每个 8、合计 16，第一插件第九任务等待后成功，各自峰值不超 8；同插件容量 1、跨插件、
  多父恢复及停止恢复等待通过。最终声学 HTTP 三拓扑及统一执行 4/4；全量真实 Model 和临时安装通过。
- ASan/UBSan 先验证 Runtime、子调用、统一宿主、Model 和声学 8/8，最后业务事实修复的客户端/错误传播 2/2；
  最后计算/清理额度析构顺序核对后，Runtime/子调用/正式宿主的 Release 与 ASan/UBSan 又各 4/4 通过。
  TSan 的本地执行和子调用 2/2。Conan 第三方库未重新插桩，未扩大 LSan 既有抑制。
- LLVM 18 检查已改手写文件格式；静态分析覆盖八个核心 TU 及最终相关 TU，实际目标依赖守卫通过。
  日志：build/verification/plugin-local-admission/ 下的 release-final3.log、final-recheck.log、
  continuation-fix-tests.log、http-final.log、asan-accepted-tests.log、asan-continuation-tests.log、
  tsan-accepted-tests.log、format-final.log、tidy-final.log、dependencies-final.log。

升级或回退须 Platform 与所有插件停机后整套切换，旧任务不重放；配置与数据保留。

## 2026-10-23：固定 RPC 命名空间与接入版本校验

本轮接续 `6cbd5ac6`，仅简化版本机制；实际命令、失败及范围外发现见
[整改记录的后续章节](remediation/plugin-local-admission-2026-10-23.md#后续整改简化-rpc-版本维护)。
版本唯一来源仍为 `cmake/DcpRpcVersion.cmake`，本轮因服务名变化升至 15；九份普通 Proto 使用固定命名空间，
不生成 Proto 模板或 `dcp::rpc` 别名，仅生成一个接入版本常量头。插件登记、节点登记、反向探测双向校验版本，
缺失/不匹配即拒绝，版本不进入广告、任务消息、业务值及数据库。HTTP v4、BTL1、Model ABI 和数据库格式保持。

- 最终官方 Release 构建通过，正式 Platform、声学和 Model 均完成链接，`build-final.log`。
- 101 项首轮 99 通过；一项为新增测试 TEST/TEST_F 命名冲突，已修正；一项为声学微小浮点差异导致安装按位比较失败。
  接入、真实实例、线上合同、临时安装及声学 HTTP 三拓扑复检 11/11 通过（组件安装 110.40 秒）。
  本轮真实 Model 进程通过；没有把首轮失败记录当作一次全绿。
- 最终 Proto/元数据/目标依赖/测试选择及方法绑定消费者 6/6 通过；节点 RPC 夹具分配器修正后 Release 1/1 通过。
- ASan/UBSan 首轮 5/6，通过项为插件登记客户端/会话、真实实例、节点客户端及插件 RPC；
  节点 RPC 夹具 nothrow new/free 配对问题修正后 1/1 通过，六个消费者最终均已通过；
  保持泄漏和 alloc_dealloc_mismatch 检查，仅使用既有 BrpcLeak.supp，未新增抑制。
- LLVM 18 格式检查 60 文件、八个核心 TU 静态分析及最后方法校验 TU 复检、实际目标依赖守卫通过。
  未改同步机制，未跑 TSan，未验证 ARM 或性能上限。

所有本轮日志在 `build/verification/rpc-simplification/`；失败 BTL1 现场保留，未修改求解器或放宽数值断言。
升级和回退均须整套停机切换，旧任务不重放；本轮未提交、部署或发布。

## 2026-10-23：Platform 统一角色示例与安装交付

源码仅保留 `config/platform/example.platform.yaml`，以 `---` 分隔 combined、control、execution 三段；
删除原 `config/platform.yaml`、`config/platform/control.yaml`、`config/platform/execution.yaml`。
CMake 从第一段 combined 生成 `build/<模式>/generated/config/platform.yaml`，与统一示例一起安装到 `conf/`，
无需维护第二份默认源配置。开发入口默认使用生成配置，直接运行正式程序默认读取 `conf/platform.yaml`。
手工选段可另存运行配置；`dcpctl role set` 仍自动修改、校验并重启同一份 `conf/platform.yaml`，不生成角色专属文件。
插件按配置约定连接本机 execution/combined，未增加同机接入校验。

本轮实际命令与结果（日志：`build/verification/platform-config-example/`）：

- `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release`：通过，`build-final.log`。
- 在独立网络及真实 cgroup 的既有隔离入口中执行
  `python3 scripts/run_tests.py release --regex '^(dcp_scripts_(component_packages|package_install|plugin_db|build_delivery|dev_entrypoints)_test|dcp_platform_application_config_command_test)$' --output-on-failure`：
  6/6 通过，`tests.log`。正式组件重新打包及临时安装 110.31 秒通过，包及安装树均验证包含
  `conf/example.platform.yaml`；三个示例段由包内正式程序分别解析校验。生成默认配置与 combined 段正文一致。
- 追加无分隔符、首段非 combined 的配置失败回归后，`dcp_scripts_plugin_db_test` 精确复检 1/1 通过，
  `generation-boundaries.log`；不接受无效示例静默生成默认配置。
- `python3 scripts/verify.py format` 检查四个涉及默认路径的手写 C++ 文件通过（`format.log`）；
  `bash -n scripts/dev/run.sh docker/scripts/build.sh` 通过。
- 为 Compose 提供 DCP_PLATFORM_CONFIG 及两个 cgroup 根路径后执行
  `docker compose -f docker/docker-compose.platform.yml config --quiet` 通过（`compose.log`），未启动容器或验证镜像运行。
- `tar -tzf build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz` 精确核对两份 Platform 配置均在新归档内。
  归档及 SHA-256 已重新生成，原先已解压的目录不因重新打包而自动更新。

未修改算法或并发机制，本轮未运行 Sanitizer；未提交代码或安装到宿主 `/opt/dcp`。

## 2026-10-23：固定运行路径收口

Platform 不再读取投影、结果、载荷和日志路径配置，正式进程使用安装根下的固定布局。
声学和 Model 固定读取 `db/plugin.db`，缓存与日志通过 `ConfigurePluginPaths` 按组件及实例名派生，
声学快照位于同实例的数据目录；实例名不能包含路径分隔符或越出运行目录。
Model 删除 plugin_db、payload_directory、log_file 原生 flags，model_dir 继续选择算法包；
安装工具、开发入口、容器命令、示例和当前文档同步。旧 YAML 路径字段不再读取，安装器保留旧正文及文件，
不自动搬运数据。内部 Options 继续支持测试隔离，不新增路径管理器或运行状态。
`--describe_config` 的实际日志/投影路径仍供运维消费，RPC、数据库格式、HTTP、BTL1 和 Model ABI 均未改变。

本轮实际命令与结果（日志：`build/verification/fixed-runtime-paths/`）：

- `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release`：正式 Release 构建通过，最后复检见 `build-final.log`。
- 通过独立网络、真实 cgroup 的隔离入口执行
  `python3 scripts/run_tests.py release --suite platform --suite plugin_framework --suite model --suite scripts --suite http-e2e --output-on-failure`：
  首批 97 项中 86 项通过，11 项失败，见 `tests.log`。其中角色候选旧断言与 M1 夹具仍读取旧路径，已同步；
  包内示例不一致发生于打包后继续编辑模板注释，稳定源码后重新打包。
- 精确复验命令为
  `python3 scripts/run_tests.py release --regex '(fast_acoustic|scripts_component_packages|platform_((data|m1|cancellation|nested)_|application_config)|plugin_process_options|model_(cli|process))' --output-on-failure`：
  30 项中 29 项通过，覆盖正式 Model 进程/CLI、两个配置消费者、插件路径规则、16 个 M1/子调用拓扑及 8 项声学测试，
  包含声学 HTTP combined、control/execution、多节点三拓扑，见 `tests-final.log`。
- 上述安装测试在重启恢复后的声场逐字节断言处失败，保留现场 `build/release/bundle-consumer-ut2nijb2/`。
  BTL1 头和长度一致，15 个值中 2 个差异，最大 `7.62939453125e-6 dB`，见 `numerical-boundary.log`。
  与既有并行浮点波动记录一致；本轮没有修改求解器或放宽断言，作为范围外 P2 偶发风险保留。
  单独运行 `python3 scripts/run_tests.py release --regex '^dcp_scripts_component_packages_test$' --output-on-failure`：
  **1/1 通过，128.07 秒**，完成重新打包、临时安装、角色切换回滚、声学重启恢复和 Model 导入启停，见 `package-recheck.log`。
- 三批按测试名汇总的最终结果为 **105/105**，见 `summary.json`；这是分批最终通过，不是一次全量测试全绿。
- LLVM 18 格式检查 **10 个 C++ 文件**、修改的 **14 个 Python AST**、**3 个 Shell 语法**及 `git diff --check` 通过，
  见 `quality-final.log` 与 `quality-selection.json`。
- `python3 scripts/verify.py tidy --mode release` 检查 PlatformConfig、PluginProcessOptions、FastAcousticMain、ModelMain
  四个生产 TU 通过，见 `tidy.log`，保留已有命名和 optional 转换提示。
  额外检查 ModelProcessTest TU 未通过：未修改的 CheckHttpAbi 中 11 处 optional 访问被静态分析阻断
  （当前第 620–636 行），见 `tidy-consumer.log`。本轮进程工作目录修改无新增诊断，未增加抑制；
  该测试维护问题记为范围外 P2，建议单独增加显式缺失分支，不将其写为静态检查通过。
- 交付归档 `build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz` 与 SHA-256 重新生成；
  `delivery.log` 确认两份包内示例与源码一致、默认 Platform 无路径字段，摘要为
  `952760ed6957a3c42a4e1061325bd0861a8f6f070828039adf23b9f3da5b3bec`。

本轮未修改线程同步、算法或资源生命周期，未运行 Sanitizer、ARM 或真实容器运行验收。
未提交代码、部署或发布；现有已解压目录不会随重新打包自动更新。


## 插件统一 endpoint 与 Model YAML 入口（分阶段验证）

目标是消除插件监听/公布地址的重复状态，并将 Model 部署选择收口到与声学相同的配置入口。
原 PluginProcessOptions 保存 listenEndpoint/advertiseEndpoint，ModelMain 逐项接收部署 flags，
部署工具还从 model_ports/model_resources 拼接同一批值，存在多处维护及不一致风险。
本轮依次完成公共启动参数与消费者、Model 输入与导入流程、文档和交付验收。

实现与兼容性边界：

- PluginProcessOptions 只维护 endpoint；PluginTaskEndpoint 用它监听，PluginHostGeneration 用同一值登记。
  声学 YAML 使用 endpoint，platform_endpoint 继续表示登记/续租目标，不增加插件监听端口。
  旧 listen_endpoint/advertise_endpoint 不再作为输入入口；缺少 endpoint 时明确失败。
  固定地址校验拒绝通配地址和动态端口，不增加仅允许回环或同机接入的校验。
- Model 正式参数仅为 config、inspect、describe_config、verify。model_dir、地址、实例名、H/M/W 和可选
  max_running 来自同一 YAML 快照；max_running 省略继承包声明，显式值必须为正且只能降低。
  inspect 只读取 model_dir 并匹配身份；verify 仍在硬边界内校验 ABI，不要求服务地址。
- dcpctl plugin import 同时发布原模型包与 plugins/model/conf/<实例名>.yaml，发布配置失败回滚包目录。
  实例 YAML 是端口和 H/M/W 的唯一来源，安装状态不再维护 model_ports/model_resources 副本。
  端口分配读取正式配置描述和本机监听；描述失败明确终止，不覆盖已有包或配置。
  角色切换通过既有候选/回滚流程更新 Model YAML 绑定，卸载及重装保留配置和包元数据。
- 开发入口、容器入口、运维状态与校验共用 --config 路径；源包 Model manifest 增加 config_root 定位。
  旧 Model 部署 CLI 参数明确拒绝，已有模型需先准备实例 YAML；不提供两套输入的混用适配。
- 未增加运行管理器、状态副本或依赖；RPC 版本、HTTP v4、BTL1、Model ABI、静态身份库及运维投影格式保持。
  不改变目录布局、算法、并发或真实退出机制，不部署中间状态。

实际验证：

| 阶段与命令 | 结果及证据 |
|---|---|
| endpoint 阶段：`DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release` | 正式构建通过；build/verification/plugin-endpoint/build.log |
| 隔离网络及真实 cgroup 中执行 `python3 scripts/run_tests.py release --suite platform --suite plugin_framework --suite model --suite scripts --suite fast_acoustic --suite http-e2e --output-on-failure` | **105/105**，416.15 秒，含声学三拓扑和临时安装；plugin-endpoint/tests.log |
| Model YAML 切换后，同入口执行 `--regex '^(dcp_model_(cli|process)_test|dcp_scripts_(package_install|dcpctl_status|dev_entrypoints|build_delivery|deployment_control|resource_control)_test)$'` | 首轮 **6/8**；两项为开发入口和角色切换夹具沿用旧输入/调用数，已同步；model-config/tests-focused.log |
| `--regex '^(dcp_scripts_(dev_entrypoints|deployment_control|watchdog)_test|dcp_platform_(multi_node_e2e|combined_e2e|combined_remote_e2e)_test)$'` | **6/6**，93.22 秒；model-config/tests-consumers.log |
| `python3 scripts/run_tests.py release --suite model --suite scripts --suite http-e2e --output-on-failure` | **24/24**，237.61 秒；完整打包/安装 122.68 秒通过，含 Model 导入、资源边界、角色切换、卸载/重装与第二模型端口隔离；model-config/tests-final.log |
| 补充手写 YAML、缺失 model_dir 和已有实例配置保护后，`--regex '^(dcp_scripts_package_install_test|dcp_model_cli_test)$'` | **2/2**，10.64 秒；model-config/tests-added.log |
| `python3 scripts/verify.py format` 显式选择当前 18 个手写 C++；修改的 Python AST、Shell 语法及 git diff --check | **18 C++ / 19 Python / 4 Shell** 通过；model-config/quality-final.log，选择清单沿用 plugin-endpoint/quality-selection.json |
| `python3 scripts/verify.py tidy --mode release`，选择 PluginProcessOptions、PluginTaskEndpoint、PluginHostGeneration、FastAcousticMain、ModelMain；Model YAML 修改后单独复检 ModelMain | 生产 TU 通过，保留既有提示，无新增抑制；plugin-endpoint/tidy.log、model-config/tidy.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 实际生产禁链、源码/头依赖、测试链接和动态库检查通过；model-config/dependencies.log |
| 解包后直接调用正式 Model 的 --helpxml，并验证 Model manifest、两份配置示例及归档摘要 | 包内仅有四个 Model 自有 flags，config_root 正确，示例与源码一致；model-config/delivery.log |

按测试名归并本轮各阶段的最终结果为 **105/105**（model-config/summary.json），不将首轮失败日志写成通过，
也不将 endpoint 阶段的一次全绿等同于 Model 变更后的全量复跑。Model 变更后的相关消费者均另行验证。
末尾交付诊断曾直接比较原始构建 ELF 与安装加工后的 ELF；两者因正常 strip/RPATH 处理不能按字节比较，
已改为实际运行包内程序核验入口与元数据，没有放宽业务断言或修改正式打包流程。

当前归档：build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz；SHA-256：
`2195c2a6fa073ee0dc44aee526eeb326093994d2a536c6499d4998bde3c1150a`。

本轮未修改线程同步或算法，没有运行 Sanitizer、ARM 或真实容器运行验收；容器入口只验证脚本接线。
既有 ModelProcessTest HTTP 辅助函数的 optional 静态阻断仍按前述 P2 记录，不声称测试 TU 全量 tidy 通过。
未提交、部署或发布，原先已解压目录不会因归档更新自动替换。


## 2026-10-24：剩余运维、配置与验收问题整改

本轮保留原有未提交修改，继续采用 1 control/combined + N execution；插件归属由本机部署配置约定，
不增加同机接入限制，不改变 RPC/HTTP/数据库格式、算法或计算并发合同。
所有本轮日志位于 `build/verification/residual-cleanup/`。

完成行为：

- 运行数据统一为 `data/db/plugin.db`、`data/results/`、`data/cache/` 及 `data/plugins/<组件>/<实例名>/`；
  DCP 日志为 `logs/platform.log`、`logs/plugins/<组件>/<实例名>.log`，console 为 `logs/console/`。
  完整安装先停止旧代，再在生命周期锁内整目录迁移；SQLite 主库和 sidecar 一起移动。
  新旧位置冲突、活动进程、链接和部分迁移失败均保留数据并拒绝；文件安装异常逆序归还。
- console 按不超过 64 KiB 的字节块捕获，单文件 50 MiB、另保留五份归档，不依赖换行。
  磁盘失败终止所属进程组并继续有界排空 PIPE；创建取消同样排空未交付的管道，避免 wait() 堵塞。
  监督器等待输出实际尾部后才释放组身份；manual/systemd 共用进程内轮转，systemd 的早期错误交给 journal。
- Platform、声学、Model 正式入口校验完整字段路径，未知、重复、已移除字段及错误映射结构明确失败。
  旧配置不再静默失效，安装器保留原文，不猜测改写；升级前须按示例更新。
- ModelProcessTest 的 CheckHttpAbi 对缺失 optional 显式返回，随后仅借用已确认响应，静态阻断消除。
- 原核 AddToField/AtomicAddCpx 以单精度原子加法累加，线程交错改变浮点次序。
  既有失败现场两份 BTL1 头完全相同，15 个值中 2 个有差异，最大 `7.62939453125e-6 dB`；
  用最终共用比较器重放通过，见 `numerical-evidence.json`。
  安装恢复与已有 HTTP/原核对照共用 `1e-3 dB` 绝对差边界，仍严格检查标识、维度、完整长度、有限值，
  新增截断、多余字节、错标识/维度、NaN 和超差负例；不改算法或宣称逐字节复现。

实际命令和结果：

| 命令/范围 | 结果与日志 |
|---|---|
| `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release` | 正式三程序构建通过，build.log；后续测试入口自动重编消费者，tests-recheck.log |
| 独立网络及真实委派 cgroup 中，`python3 scripts/run_tests.py release --suite infra --suite platform --suite plugin_framework --suite model --suite scripts --suite fast_acoustic --suite http-e2e --output-on-failure` | 首轮 115 项，104 通过、11 失败；tests-first.log。保留全部失败，未将该轮写成全绿 |
| 同入口 `--regex '^(dcp_scripts_(component_packages|watchdog)_test|dcp_platform_(application_(test|config_test|config_command_test)|job_result_store_test|multi_node_e2e_test|combined_e2e_test|combined_remote_e2e_test)|dcp_http_e2e_test|dcp_fast_acoustic_http_(combined|control_execution|multi_node)_test)$'` | 12/13，失败仅为安装夹具旧日志位置断言；tests-recheck.log。含结果存储真实目录搬迁后身份/正文/原到期时间恢复 |
| 同入口 `--regex '^dcp_scripts_(offline_bootstrap|package_install|component_packages)_test$'` | 2/3；离线自举 67.30 秒、安装脚本 116.40 秒通过。最后一项因卸载夹具同时造出新旧目录而按预期触发冲突；tests-delivery.log |
| 同入口 `--regex '^dcp_scripts_(component_packages|watchdog)_test$'` | 最终 2/2，监督器 28.93 秒，真实打包安装 147.67 秒；package-final.log。含将离线旧布局整目录迁回后的实际启动、身份/结果索引/保留数据、卸载重装及 purge |
| `python3 test/scripts/test_watchdog.py`，及 console 磁盘失败/组身份保留/创建取消专项 | 完整集合 53/53，专项 3/3；watchdog-tail-final.log、console-failures-final.log，官方入口最后再次通过 |
| `python3 test/scripts/test_package_install.py` | 113/113，104.24 秒；install-direct.log。迁移冲突/链接/活动进程/部分失败回滚和 BTL1 负例均包含其中 |
| `python3 scripts/verify.py format`，显式选择本轮 15 个手写 C++；修改 Python AST、git diff --check | 15 C++ / 13 Python 通过；quality-final.log，选择见 quality-selection.json |
| `python3 scripts/verify.py tidy --mode release src/infra/config/YamlReader.cpp src/platform/application/PlatformConfig.cpp src/plugins/FastAcoustic/FastAcousticMain.cpp src/plugins/model/ModelMain.cpp test/plugins/model/integration/ModelProcessTest.cpp` | 五个 TU 通过，保留提示级命名/复杂度等诊断，无新增抑制；tidy.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` | 生产禁链、核心源码、实际头依赖、测试链接和动态库通过；dependencies.log |
| 提供三个部署路径环境变量后，`docker compose -f docker/docker-compose.platform.yml config --quiet` | 配置接线通过；compose.log。只检查配置，未启动容器 |

按测试名归并上述各轮最终结果为 **115/115**（summary.json）；这是分批最终通过，不是一次全量全绿。
首轮失败分别由旧路径/旧的静默忽略断言、遗漏新增工具清单及脚本测试时限触发；配置根类型原有异常类型已保留。
两个脚本集合实测接近或超过旧时限：自举直接运行 65.36 秒，安装直接运行先后 117.43/104.24 秒，
隔离 CTest 中出现 60/120 秒超时。仅将对应测试时限设为 120/180 秒，不改变任何生产期限或移除断言。
真实卸载夹具先按新布局保留数据，再在旧代退出后模拟旧布局，复装实际验证迁移；目录冲突拒绝规则保留。

最终交付 `build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz` 与摘要已生成，SHA-256：
`6cbfb7c6d82cb0c07a4a2e60830e34274c59f61ae92d1edfb8b51e6d18c5acfc`。
归档含新 console_log.py，四个部署实现与最终源码逐字节核对一致。

未提交、部署宿主 /opt/dcp 或发布；旧解压目录不会自动更新。本轮未运行 Sanitizer、ARM、真实容器运行，
也没有十几台机器的实网容量证据；这些属于目标环境验收，不能以本机多节点回归代替。


## 2026-10-24：执行与运维链路优化

本轮以 `build/verification/execution-ops-optimization/baseline*` 保存开始时的工作区与未跟踪文件。
原有日志轮转、固定目录、安装迁移等改动继续保留，不计为本轮新实现；本节仅使用本轮执行结果。
用户追加选择已落实：移除 YAML 字段白名单，未知键直接忽略；支持字段仍校验必填、类型和业务范围。
本节取代上一章节中“未知或旧 YAML 字段拒绝”的配置策略，旧验证记录仍保留其当时含义。

### 最终实现及行为证据

- watchdog 正式启动不再创建自动 verify 进程及其临时资源组；显式 verify、导入验证、资源描述、正式
  cgroup、初始化与登记确认保留。新增用例断言启动不调用 verifier，初始化失败仍回收并保留原生 console 诊断。
- 一次 status all 只发现一次实例、读取一次 manifest，三个插件最多描述四个配置；Platform 描述同时供
  路径和状态使用。成功与失败均在命令内复用，下次命令重新读取，单实例错误不阻断其余展示。
- PluginRuntime 与 ExecutionRuntime 共享同一份不可变 PluginInstanceConfiguration，子调用使用其中预算的
  aliasing shared_ptr；不再逐字段搬运配置。新增非协作任务回归证明外层对象退出后配置仍覆盖真实线程尾部。
- 首次执行和父任务恢复进入同一 FIFO ready 队列，由监控线程通过 RuntimeActivity::TryAcquire 授予额度。
  生命周期记录不再决定计算容量；排队不创建业务等待线程，恢复继续使用原线程及原会话额度。
  顺序回归覆盖新任务先入队和恢复先入队；正式双插件闸门仍证明各 8、合计 16，第九任务受原本地队列约束。
  取消、超时、异常、阻塞回调、捕获析构与清理通道保持真实退出合同；新增排队捕获析构重入快照回归。
- 投影继续每秒重新采样。内容相同时仅事务刷新元数据；触发器证明插件表不重写，内容变化仍完整事务对账。
  比较归入 NodeSnapshot 与 RuntimeSnapshot 的 operator==，覆盖实际广告而非共享存储地址；空共享视图按空集合比较。
  本机序号不变但广告变化仍提交；采样失败不保鲜，失败与重建释放比较基线，下一轮恢复完整对账。
- 回归定位并修复启动取消竞态：未交付进程可能尚未进入资源组，取消时同时回收已取得的进程句柄与所属组，
  再排空 PIPE。新增确定性用例模拟尚未入组；不依赖延长超时或手动终止进程使最终用例通过。

### 实际命令与结果

以下日志相对 `build/verification/execution-ops-optimization/`；均在最后相关源码修改后重新构建。

1. `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release` 成功，最终增量无待构建目标
   （`build-acceptance.log`）；阶段构建另见 `build-config.log`、`build-fifo.log`。
2. 正式隔离入口为 `bash build/verification/rpc-simplification/run-regression.sh`，内部使用 systemd 用户
   委派、独立网络与 loopback，清空 capabilities，EUID 保持 1000；没有启动宿主 /opt/dcp 服务。
   最终参数如下，115/115 通过，CTest 总耗时 377.60 秒（`acceptance-final.log`）：

   ```bash
   bash build/verification/rpc-simplification/run-regression.sh \
     --suite platform --suite plugin_framework --suite model --suite scripts \
     --suite fast_acoustic --suite http-e2e --suite infra \
     -- --parallel 1 --no-tests=error
   ```

   其中临时组件安装 109.87 秒、看门狗 54 用例所在目标 18.93 秒；声学 HTTP combined、
   control/execution、multi-node 分别 16.21、12.55、12.74 秒。单独 `python3 test/scripts/test_watchdog.py -v`
   54/54，18.977 秒（`watchdog-cancellation-fixed.log`）。
3. ASan/UBSan：`cmake --build build/local-admission-asan --parallel 2 --target` 构建
   dcp_plugin_execution_runtime_test、dcp_plugin_child_calls_test、dcp_plugin_unified_execution_test、
   dcp_plugin_host_lifecycle_test、dcp_platform_projection_runtime_db_test，随后：

   ```bash
   ASAN_OPTIONS=detect_leaks=1 \
   LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp \
   ctest --test-dir build/local-admission-asan --output-on-failure --parallel 1 \
     -R '^dcp_(plugin_(execution_runtime|child_calls|unified_execution|host_lifecycle)|platform_projection_runtime_db)_test$'
   ```

   5/5 通过，5.55 秒（`asan-acceptance-build.log`、`asan-acceptance-tests.log`）。保持泄漏检查，
   仅沿用既有 brpc Server::StartInternal 抑制，没有新增抑制。
4. TSan：重编 build/acoustic-tsan 中 execution_runtime、child_calls、unified_execution 三个测试目标后，
   `ctest --test-dir build/acoustic-tsan --output-on-failure --parallel 1 -R '^dcp_plugin_(execution_runtime|child_calls)_test$'`
   2/2 通过，5.72 秒（`tsan-acceptance-build.log`、`tsan-acceptance-tests.log`）；
   `build/acoustic-tsan/test/plugins/framework/dcp_plugin_unified_execution_test --gtest_filter='UnifiedExecutionFaultTest.*'`
   1/1 通过，覆盖停止期间恢复等待与有界清理（`tsan-unified-fault.log`），无 DCP 竞争抑制。
5. LLVM 18：最终 10 个生产 TU 静态分析返回 0（`tidy-acceptance.log`）。命令使用
   `clang-tidy-18 -p build/release --extra-arg=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 --extra-arg=-Wno-unknown-warning-option`，
   分析 YamlReader、PlatformConfig、FastAcousticMain、ModelMain、NodeProjection、RuntimeDb、
   ExecutionRuntime、RuntimeActivity、PluginRuntime、ChildCallSession；保留既有提示级告警。
   显式 GCC 路径用于匹配 GCC 15 标准库；兼容参数仅处理 Clang 不认识的 GCC 告警选项，未关闭项目 Werror。
6. `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` 通过生产禁链、源码、实际头依赖、
   测试链接及动态库检查（`dependencies-final.log`）。`clang-format-18 --dry-run --Werror` 覆盖当前修改的
   31 个手写 C++ 文件，12 个修改 Python 文件 AST 与 `git diff --check` 通过（`format-and-syntax.log`）。

### 失败、修复与验证边界

- 初轮配置收口遗漏独立机制、Model 与声学测试旧字段及辅助 include，编译失败后同步消费者重编；
  新 FIFO 用例最初缺父绑定，补齐真实子调用绑定。尾部新用例的 shared promise 调用错误已修复并重编。
- 早期状态发现遗漏自定义组件、描述 timeout 被扩大，均已恢复正确组件发现与原来的 5/10 秒边界。
- 中间完整回归出现 watchdog 90 秒超时，随后定位为上述创建取消早于入组的真实竞态；最终没有扩大测试时限。
- 配置策略调整期间，Platform 候选、集成和声学安装夹具仍断言旧白名单；已同步忽略语义。
  声学 enabled_operations 属于被读取的公共能力字段，其操作覆盖拒绝继续保留，未按未知字段绕过业务规则。
- 首次 TSan 使用未重编的门禁对象时异常通知用例中断，最终完整重编后的本地专项通过。
  早期扩大到完整 unified_execution 时出现跨 brpc/bthread 的竞争报告；Conan brpc 未插桩，不能据此可靠判定，
  未把报告当作通过或添加宽泛抑制。投影全套还遇到 TSan 不支持多线程 fork 后创建线程，相关日志保留于
  `tsan-tests.log`。最终 TSan 结论限定于本地原生线程调度、子调用和无 RPC 的停止恢复专项，
  不声明完整 brpc 链路或投影跨进程全套经过 TSan 验证。
- 线程创建失败的归还路径已静态核对；本轮未使用系统线程耗尽注入 pthread_create 失败。
  真实跨机规模、ARM、宿主部署与全依赖重新插桩均未执行。RPC/HTTP/BTL1/Model ABI/数据库格式保持；
  本轮没有提交、部署或发布。

## 2026-10-24：当前C++17简化五批实施

本次执行[当前C++17简化执行方案](cpp17-simplification-execution-plan-2026-10-24.md)第2节五批；分批差异和行为证据见该文第7节。只简化实现及测试辅助，未实施F1–F7或C++20，CMake、Conan、协议、数据库格式、外部声学工具/原核/算法及Model外部动态库保持现状。四份原审查报告SHA-256保持，未提交、部署或发布。

### 实际命令与结果

证据目录为build/verification/cpp17-simplification/。五批组合阶段（H01恢复原样前）定稿后执行：

~~~bash
DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release
DCP_BUILD_JOBS=2 bash build/verification/rpc-simplification/run-regression.sh \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic \
  -- --parallel 1 --no-tests=error
~~~

Release构建通过（final-build.log）；现有run-regression.sh封装最终仍执行官方scripts/run_tests.py，提供真实委派cgroup与独立网络/loopback，EUID保持1000并清空capabilities，没有启动宿主安装服务。选择确认104目标后实际**104/104通过、失败0、跳过0，212.42秒**（final-selection.json、final-tests.log）。七模块目标数依次3/10/4/61/14/4/8，覆盖unit 56、integration 23、system 25。共享测试头的所有已注册C++消费者随组合重编运行；正式声学HTTP消费者合同、combined、control/execution、multi-node分别22.22、16.33、12.67、12.82秒。

组合阶段官方python3 scripts/verify.py format显式覆盖51个C++文件，通过（final-format.log）；git diff --check通过（final-diff-check.log）。33个生产cpp（含后来恢复原样的HttpRoute）的分批官方tidy无阻断，原规则和提示级诊断保留。最后平台/传输四个生产TU及三个Proto消费者测试TU的合并检查通过（batch5-tidy-platform-transport.log）。

### 静态检查未通过项与验证边界

部分测试完整TU的官方tidy退出1。用同一规则、当前编译数据库和头文件，以VFS替换HEAD主源文，再按未变行/列/消息逐条归因：

| 测试TU | HEAD/当前阻断数 | 新增 | 证据前缀 |
|---|---:|---:|---|
| PlatformHttpServiceTest | 51/51 | 0 | batch1-tidy-http- |
| ModelPackageTest | 5/5 | 0 | batch4-tidy-model- |
| JobServiceTest | 14/14 | 0 | batch5-tidy-job-service- |
| UnifiedExecutionTest | 2/2 | 0 | batch5-tidy-unified- |
| ModelPluginTest | 7/7 | 0 | batch5-tidy-model-plugin- |

共79条既有bugprone-unchecked-optional-access阻断，新增0；各前缀baseline.log、current.log和comparison.json保留实际诊断。十次完整TU分析均退出1，归因脚本退出0只代表对照匹配，不能记为tidy通过。基线只替换主源文、辅助头保持当前，不宣称全仓或整个HEAD树静态检查通过。没有新增重复校验、通用包装或放宽抑制；既有测试静态阻断作为范围外事项保留，后续结合GTest终止断言逐点评估。

早期HTTP新回归曾新增6条同类阻断，已改为一次if失败退出，最后基线/当前均51；未采用ASSERT后再次判空的重复检查。PL2原摘要复制建议经调用矩阵核对后改为删除不可达转换，不把死分支删除算成运行时复制收益。

R03正常正式进程消费者已执行，异常父路径组件拒绝仅有静态等价核对。未执行全配置、Sanitizer、性能基准、ARM、真实跨机容量或宿主部署验证，旧章节的其他任务结果不作为本轮新增证据。当前五批实现和行为验证结束；C++20及F1–F7仍属于后续工作。

### H01用户复审后的最终状态

固定路由表恢复const map与map::find，HttpRoute.cpp与HEAD逐字节相同。原array<pair<...>, 3>只省进程初始化时少量节点分配，却增加数量维护和查找样板，没有测量证明业务收益；H01改记保持现状，不算已简化项。最终实际差异为50个C++文件，生产cpp为32个，最终清单h01-final-selection.json。

恢复后官方Release构建通过（h01-map-build.log），同隔离入口选择--regex '^dcp_platform_api_(route|server|service)_test$'，3/3通过、13.80秒（h01-map-tests.log）；单文件官方format/tidy均退出0（h01-map-format.log、h01-map-tidy.log）。之前104/104为恢复前组合记录，最后仅重跑这三个受影响目标，不合计为107个独立测试，也不宣称再跑七套件；其他已通过检查未受影响。

### H01后的其余简化复审

继续按可理解性标准检查当前差异，收窄五处：RuntimeDb恢复原版本配对OR、保留完整marker借用；cgroup恢复原短循环、保留路径复用；观察排序保留共享earlier、显式时间优先/任务ID次序；Model路径前缀恢复原组件循环；Job限额从默认值复制后具名设置输入/结果上限。没有新增测试、公共API、抽象、校验或未来批次。

五文件官方format通过（readability-review-format.log），Release构建通过（readability-review-build.log）。同隔离入口使用执行方案7.8的精确regex，10/10通过、失败0、跳过0，28.04秒（readability-review-selection.txt、readability-review-tests.log）；包括JobTestSupport全部六消费者和正式声学HTTP消费者合同22.12秒。四生产cpp官方tidy退出0，提示级诊断保留（readability-review-tidy-production.log）。JobServiceTest完整TU官方tidy退出1，旧14条/当前14条、新增0；主源文和规则hash不变，逐行/列/消息与旧日志对照匹配（readability-review-tidy-job-service.log、readability-review-tidy-job-service-comparison.json）。归因脚本退出0不计为tidy通过，未重复跑HEAD基线；79条既有测试阻断仍按原表保留。

本轮最终差异仍为50个C++文件；此前104/104组合、H01恢复后3/3与本次10/10分别保留其源码阶段，不相加或声称后两轮重跑七套件。cgroup异常父组件拒绝仍仅静态等价证据，其他未覆盖边界同前，C++20/F1–F7继续未执行。

### 本轮提交交付

用户在最终复审后授权commit，纳入本轮实现、回归与配套文档；以上“未提交”为各阶段验收时状态。没有进一步源码变更，沿用104/104组合、H01后3/3及最后10/10的分阶段证据，不重复检查；提交前检查暂存清单和空白。既有测试tidy阻断如实保留，未部署或发布。
