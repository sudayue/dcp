# 支撑域数据结构与 API 设计审查

日期：2026-10-18。冻结基线 HEAD 7c0b94273963f69f6fabb8c9f5cfbfcda5452428 加冻结时已有改动。只修改本报告、台账和自检；未修改生产或测试源码，未提交。

## 范围与覆盖

支撑域 **251 个文件**：infra21、scripts20、docker15、config9、resources/db9、cmake10、根CMakeLists1、conanfile1、conan9、examples8、test146，以及根docker-compose.yml、CI workflow各1。完整路径、SHA和文件状态见台账；.offline-env的116份环境/下载缓存单列排除，忽略的镜像归档不当手写源。

台账共 **11,511 条**，其中203条具名语义记录。声明防漏和设计判断分别记录：

- 本报告直接关联 **1,463个C++手写符号**，包括294字段、627参数；覆盖infra、共享测试辅助、infra测试、性能探针、示例、contracts测试、platform api/application/node/projection测试。每个USR关联具体裁决、理由、来源、所有权和不变量。
- 其余测试手写实体由独立报告逐项核对：job/execution842项、plugins/FastAcoustic926项、transport286项，见tests-platform-execution.md、tests-plugins.md及各自ledger/self-check。生产合同结论没有被外推为测试夹具字段已审。
- **850个TestBody**均有实际TEST名称、断言、调用及同文件断言helper；**7,535个GTest生成符号**只分类，不计手写设计。已纠正124个被宏父树误盖的局部类型/字段；参数化注册宏按真实生成来源归类。
- 全部 **43份Python**逐AST对账：44类、866函数（含87 async）、1,239参数；类体/实例字段、6个可调用方法别名及外部写入夹具属性另核对，无缺项。20份test/scripts之外的6份系统/外部消费脚本也完整读实现/收尾并入台账。
- 非C++另列 **178个JSON路径、36个YAML键、53个SQL列、10个历史/当前表定义、22个实际HTTP示例请求**。运行包清单、安装状态、PID、看门狗socket/状态、CLI、CMake/Conan字段在具名语义记录中逐项裁决。测试Proto的2消息、3字段、1 RPC和reserved标签另审；全仓为10份生产Proto加1份测试Proto。

support-self-check.json保存精确口径、符号/函数/参数/字段差集、重复、源SHA及跨域归属。统计通过证明清单和具体裁决相对应，不证明未执行行为已经通过。

## 已确认问题与最小整改

| 编号 | 优先级/证据 | 问题、最小整改与验收 |
|---|---|---|
| SP01 | P2，静态确认 | scripts/build/package.py:27–29的ElfInspection两字段只有测试读取，生产:84丢弃返回，:45–49/56仍计算ABI/NEEDED。删除无消费结构和计算，保留ELF头、目标架构及相对RPATH拒绝。同步原测试，验证错误架构、截断、绝对RPATH和真实打包；不能把无消费结果当门禁。 |
| SP02 | P3，静态确认 | watchdog.py:722/737的reset_failures=true只拒绝，生产省略，唯一true测试自证拒绝。删参数和无正向能力分支；仅显式restart清预算。enable、窗口流逝、control暂停、维护恢复都不能清耗尽锁存。 |
| SP03 | P2，mock已复现 | process_control.py:298–303的rollback首个_replace/utime失败即停止，余下原配置不恢复。逐文件尽力恢复、聚合错误，只移除成功项，失败不得报告已还原。验证两文件反向首项失败仍尝试其余、正文/权限/时间戳保持、角色不擅启用。 |
| SP04 | P3，派生表示 | FileStore.h:59的cleanupFailed恒等于FileStore.cpp:713的cleanupFailures>0，唯一生产读取HttpGateway.cpp:254。删内部字段，在HTTP边界推导；保留线上cleanup_failed和清理失败锁存额度/停止准入机制，验证metrics消费者。 |
| SP05 | P2，静态确认 | DcpBuildMetadata.json.in:9的rpc_version=10，现行v12，包原样携带。由明确唯一现行版本入口生成并同步消费者；核对config/platform.yaml:1及docker当前说明中的v10/旧主动领取/容量描述。历史迁移保持历史含义。 |
| SP06 | P2，静态寿命风险，未复现UAF | DirectDeliveryNode.h:181/193出站回调捕获this，析构:61只停自身server；PluginAuthorizationTestNode.h:28、WorkerTaskTestServer.h:136忽略排空失败。TaskStreamTest.cpp:317–332/272–278、DirectDeliveryStreamTest.cpp:167–177/593–597、TaskRpcBindingTest.cpp:191–203也在EXPECT失败后继续销毁。先禁新来源并确认出站真实排空，再销毁借用状态/目录；共享streams不可无边界全局关闭。验证阻塞ACK、迟到回调和排空超时。 |
| SP07 | P3，测试API/字段简化 | 删除无消费CloneRequest、纯转发Definition、普通值逐字段clone/identity Call；保留真实Payload独立拥有和receiver转换。另删ByteExecutor死descriptor、无调用Channel、JobService Call.target、TaskCoordinator重复deadline/忽略形参；WriteModelInfo删两个固定参数后剩5参。PluginRuntimeTest辅助器须保留传入原deadline。RuntimeDbTest.cpp:40–55/106的ReadOnlyDb拥有裸sqlite3*且隐式可复制，换既有unique_ptr+deleter；未见实际复制，不报已复现双close。系统脚本长签名可用已有argparse上下文，不造新参数袋。编译/运行原消费者，身份、原deadline、完整正文和收尾不退化。 |
| SP08 | P3，静态输入边界 | 两性能探针ParsePositiveSize（:35/:27）stoull未完整消费，会接受尾随字符或负号转换。只接受完整正十进制，0/负号/尾随/溢出在分配前拒绝。保留真实Reserve/归还/checksum；本轮未测性能。 |
| SP09 | P2，静态确认 | test_component_packages.py:202仍断言rpc_version=10，:353期待schema8，当前schema9。正式CTest在test/CMakeLists.txt:117–120注册；旧断言会阻断完整交付。同步严格现行期望和维护入口，真正运行该system目标；不能删断言或只跑模块GTest绕过。 |
| SP10 | P2，静态确认 | ComputeRuntimeTest.cpp:284–289等ASSERT可跳过Release/join，joinable线程析构terminate；RegistrationSessionTest.cpp:327–337的ASSERT可跳过release，async future先析构等待形成死锁。另有无上界future.get/登记等待、门闩提前返回使真实宿主未排空，详见两测试补充报告。致命断言前建立释放/join责任，或先记录观察、失败收尾再报告。人为阻止进入/完成，测试应在自身上界内失败并回收。已撤回CaptureGate“必永久挂死”的旧猜测：promise析构可使shared_future就绪。 |
| SP11 | P2，静态确认 | 部分SetUp失败后TearDown解引用未创建成员：ExecutionOutcomeFlowTest :110→129→215、JobServiceTest :60→63→111、TaskCoordinatorTest :47/58/59→72→77。另ModelProcessTest.cpp:460在ASSERT检查sqlite3_open后才于461接管句柄，失败返回的非空诊断handle可能漏close。按已完成装配阶段安全逆序清理，先RAII接管可失败创建的资源；逐阶段确定性失败，原断言可见，无空指针/挂起/遗失句柄，已启动资源回收。 |
| SP12 | P3，静态确认 | docker/scripts/package.sh:7直接写最终归档，docker save/gzip失败留下残片，:5又使重试因已存在拒绝。用同目录临时文件，全部成功后rename，失败只清自身临时文件。验证save/gzip失败不留目标、可再次执行、已有目标仍不覆盖。未运行Docker。 |
| SP13 | P2，静态确认，未运行反例 | test_dcp_fast_acoustic_client.py:53–55在HTTP请求线程执行case.assertEqual，失败只由HTTP框架打印。成功模式可通过客户端失败暴露；默认failure模式本就接受客户端拒绝，错误path/media/body可被遮蔽且calls仍满足。线程安全保存异常，主线程每次run_client后同步请求结束并重抛；保留真实客户端。故意错path/媒体/正文，各模式都使主测试失败；原预期错误仍只POST一次、不改输出。 |

优先简化现有实现和恢复真实失败责任，不增加Manager/Wrapper/Factory。科学样例保留原键、原单位及Boudnary既有拼写；70个路径与原核报告PG04/PG11等交叉引用，不把“可解析样例”当数学正确性证明。

## 必须保留的独立事实

- Payload的string/FileLease互斥、move-only，Receiver完整长度/已收长度/retention/变体阶段分别承担正文拥有和一次交付。
- FileStore的usedSize/unwrittenSize/readers、phase、两个物理名字创建事实和device/inode，分别处理计费、发布、外部替换和回滚；旧StoredFile身份防旧writer删新同名对象。下载名额与本地缓存读取独立，逻辑Release不截断既有读取。
- Watchdog的enabled、desired_running、process、expected_stop、budget_exhausted、retry_at不是同一状态；窗口流逝不能清耗尽。命令串行和进程代次同步各有边界。
- ProcessRecord的pid/start_ticks/executable分别承担定位、代次和信号目标核对。共享正文/组件归属、配置保留和外部入口归属影响真实回滚。
- v2–v8的source/enabled/package_digest是受支持历史迁移输入，不因现行字段退出就删读取。当前静态身份与单向RuntimeDb运维投影分开。
- 门闩entered/release、完成通知、捕获析构尾部是不同因果时刻；ReleaseOnExit、真实.so释放、完整receiver与保活不为缩短类型删除。
- 旧Global C++签名两个未使用字符串属外部约定。TL输出指针没有capacity，当前只能要求调用者按同网格分配，不能声称独立核验实际容量。

## 实际验证与限制

已执行只读文件/声明/消费者查询、Python AST、JSON解析、逐USR/参数/字段和SHA对账。根端按真实编译配置生成AST：180配置单元加3独立外部消费者，解析零error；Clang专属告警分析适配及初诊断由根端保留。没有生产构建、CTest、故障注入、Sanitizer、部署或发布；静态风险不借用历史通过记录。

SP03以python3 -B -直接调用现有rollback，文件替换及utime全部由内存mock替代：

~~~python
import sys
from pathlib import Path
from unittest import mock
sys.path.insert(0, '/home/ss/workspace/dcp/scripts/deploy')
import process_control
change = process_control.ConfigurationChange.__new__(process_control.ConfigurationChange)
change.original = {
    Path('/fake/first.yaml'): (b'original-first', 0o644, 0, 0),
    Path('/fake/second.yaml'): (b'original-second', 0o644, 0, 0),
}
change.applied = list(change.original)
with mock.patch.object(change, '_replace', side_effect=OSError('injected restoration failure')) as replace, \
     mock.patch.object(process_control.os, 'utime'):
    try:
        change.rollback()
    except OSError:
        pass
    assert replace.call_count == 1
    assert replace.call_args_list[0].args[0] == Path('/fake/second.yaml')
~~~

实际退出0；仅尝试second.yaml，first.yaml未尝试。探针证明回滚控制流，不代替真实权限、服务恢复或崩溃一致性验证。

可复核方法：

1. Git已跟踪与未忽略新增列表限定251文件，实际SHA对冻结基线；build生成物不纳入手写分母。
2. support-symbols.jsonl按origin及具名路径筛选，逐symbol_id、locations关联裁决。GTest父类不能把TestBody局部手写类型自动归生成。
3. 43份Python用ast.walk枚举ClassDef/FunctionDef/AsyncFunctionDef，按file+lineno对账；参数含posonly/args/kwonly/vararg/kwarg。类字段提取类体Assign/AnnAssign和所属类self属性写入；可调用别名标alias_API，外部写入属性另解释。
4. JSON递归保留准确路径/源行，数组用[]合并同形字段但保留全部位置。YAML核对每个实际mapping键；SQL逐CREATE TABLE列并连同完整CHECK/UNIQUE/FK/事务读取。

verify.py的SOURCE_DIRS不含resources/fastaf，--all也不覆盖该域；CMake职责清单只覆盖src h/cpp。外部桥示例和两个DcpFastAcoustic测试有独立编译入口，根端已补AST；运行需独占8710，本轮未启动。Proto、JSON/YAML/SQL、CLI、外部原核各保留自身边界，不能用一个工具或文件数量声称设计正确。
