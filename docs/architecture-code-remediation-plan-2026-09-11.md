# DCP 架构与代码整改方案

- 编制日期：2026-09-11
- 依据：[架构与代码审查报告](reviews/2026-09-11-architecture-code-review.md)
- 审查基准：`c4f9fae9eed6bfa111a779e719319139d9732bf2`
- 状态：8 项整改已完成，Phase 1～6 已验收（2026-09-11）
- 范围：本轮 A1～A3、B1～B5 共 8 项问题

## 1. 目标与边界

修复并发下的通道生命周期、计算与控制面容量竞争、插件超时与停机、执行实例隔离、插件变化上报，以及 RuntimeDb 所有权问题；建立能覆盖这些故障的回归测试和架构检查。

保留 Master + Worker + Plugin Process 三层架构，Standalone 继续组合正式 MasterApp 与 WorkerApp。核心业务类型不引入 protobuf，协议转换留在适配层。RuntimeDb 继续作为单向运维投影，不参与路由决策。

本次不包含北向 HTTP 框架替换、调度索引性能优化、历史待办清理、业务核心拆库、自动任务重试或跨 Worker 重放。新增问题单独记录，不并入当前整改。

本文件描述后续实施要求；审查时的 Debug 55/55 测试通过仅为基线，不代表以下问题已经修复。

## 2. 分阶段安排

| 阶段 | 关联问题 | 目标 | 前置依赖 | 状态 |
|---|---|---|---|---|
| Phase 1 | B1 / P1 | 修复 WorkerClient 通道生命周期与精确淘汰 | 无 | 已验收 |
| Phase 2 | A1 / P1 | 隔离业务接纳与控制面，修正限流分类 | Phase 1 完成后验收完整失败链 | 已验收 |
| Phase 3 | B2 / P1、B4 / P2 | 统一插件故障隔离、队列唤醒与停机语义 | 无代码依赖；建议按表顺序执行 | 已验收 |
| Phase 4 | B3 / P1 | 两级执行 RPC 校验预期实例 | 复用 Phase 1 精确淘汰机制 | 已验收 |
| Phase 5 | A2 / P2、B5 / P2 | 恢复变化驱动上报，保护投影唯一所有权 | 无代码依赖，两项独立提交 | 已验收 |
| Phase 6 | A3 / P3 | 补齐架构检查与 CI，完成发布验收 | 前述阶段完成 | 已验收 |

B2 与 B4 必须作为同一运行时设计整体完成验收。不能先仅补 notify，让排队请求更快进入仍被旧线程占用的执行器。

## 3. Phase 1：WorkerClient 通道生命周期

### 3.1 修改范围

- `src/master/Worker/WorkerClient.h/.cpp`
- `src/master/Job/JobService.h/.cpp` 及执行端口类型的实际声明位置
- `src/master/App/MasterApp.cpp` 中失效回调装配
- `test/master/unit/WorkerClientTest.cpp`、`JobServiceTest.cpp`

### 3.2 实施方案

1. 将缓存条目改为共享所有权，单次 Calculate 在整个发起与调用期间持有稳定引用。缓存删除只移除索引，不销毁其他调用仍使用的条目。
2. 淘汰接口不能只接收 endpoint。使用 Worker 实例身份与通道代际/条目身份进行条件删除：旧请求失败不得清除新实例或同实例新建的通道。
3. 建议由 WorkerClient 根据本次调用持有的条目执行精确缓存清理；JobService 根据固定 WorkerDispatchTarget 处理业务会话失效。清除重复或仅按 endpoint 删除的回调路径。
4. 不在持有缓存互斥锁时执行同步 RPC；继续保持 Calculate 自动重试为 0。

### 3.3 回归测试与退出条件

- 受控交错：请求 A 已取得通道、请求 B 淘汰该条目、A 再发起调用，不能出现释放后使用。
- 淘汰后新请求取得新条目，旧请求的延迟失败不删除新条目。
- 同 endpoint 新 Worker 注册后，旧请求失败不影响新会话。
- 正常成功、超时、连接失败分支继续符合原有无重放合同。
- 定向测试使用 AddressSanitizer 检查对象存活性；无法运行时必须记录限制，不能用普通测试代替内存安全结论。

## 4. Phase 2：控制面接纳与限流分类

### 4.1 修改范围

- `src/worker/App/WorkerApp.cpp`
- `src/worker/Task/TaskService.cpp`
- `src/master/Worker/WorkerClient.cpp`、`src/master/Job/JobService.cpp`
- Worker 接纳与生命周期测试、Master 客户端/任务服务测试；必要时新增 Worker 集成测试

### 4.2 实施方案

1. 取消“整个 brpc Server 的并发限制等于计算容量”的配置方式。
2. 以已有 TaskService 门禁作为计算并发的权威限制；如果增加方法级门禁，须与其容量一致，且只作用于 Calculate。
3. PluginHeartbeat、RegisterPlugin、WorkerProbe 不消耗计算槽位。保持当前服务布局，先通过真实满载测试确认控制面能够及时处理；不得把单纯提高全局上限视为完成隔离。
4. WorkerClient 显式识别 brpc ELIMIT，映射为暂时不可用，不触发 Worker 会话驱逐。
5. 保留 RPC 超时不直接驱逐的行为。对非超时错误逐项按本地 brpc 错误语义分类，不能继续把所有 Controller 失败统称为连接故障。
6. 如核实 Worker → Plugin 同类限流也被误分类，仅修复相同的错误分类问题，不扩展整个协议错误模型。

### 4.3 回归测试与退出条件

- 真实 Worker 的计算槽全部占用，持续时间超过测试配置的插件 TTL；期间多次心跳均成功，实例不被清扫。
- 满载期间 Probe 和注册请求仍能完成；超额 Calculate 快速失败，实际执行峰值不超过容量。
- 注入 ELIMIT 后 HTTP 返回暂时不可用，Worker 会话和通道不被当作失效实例摘除。
- 连接失败仍按固定实例失效，超时仍保留会话，不发生自动重放。
- 使用屏障/条件变量确认已满载后再发心跳；避免仅靠固定 sleep 推断测试前置状态。

## 5. Phase 3：插件超时隔离、队列与停机

### 5.1 修改范围

- `src/plugins/Core/PluginRuntime.h/.cpp`
- `src/plugins/Core/PluginHostAppBase.h/.cpp`
- ModelHost、PluginHost 的故障退出衔接
- `src/plugins/IPlugin.h`、`docs/architecture.md`、`docs/reference.md`
- `test/plugins/unit/PluginRuntimeTest.cpp`、宿主生命周期测试及相关集成测试

### 5.2 统一语义

采用“首次框架执行超时后隔离当前 Runtime”的保守方案：

| 状态/事件 | 接纳行为 | 已排队请求 | 已进入算法的执行 |
|---|---|---|---|
| Running | 按实际运行数和队列容量接纳 | 等待容量 | 正常执行 |
| 首次执行超时 → Faulted | 拒绝全部新计算 | 唤醒并返回故障 | 不强制取消、不重新开放其槽位 |
| Stopping | 拒绝新计算 | 唤醒并返回停止 | 在约定期限内等待处理，挂死由进程退出收敛 |
| Stopped | 拒绝调用 | 不应残留等待者 | 不再接纳任何执行 |

Faulted 不自动回到 Running。旧线程稍后返回也不能恢复当前 Runtime 的接纳能力。恢复通过启动新进程及新 instance_id 完成。

### 5.3 实施方案

1. 区分调用方是否已返回、算法是否真正结束、Runtime 是否接纳三个事实。实际运行计数只在算法真正结束时减少，且必须恰好减少一次。
2. 看门狗到期时，在统一状态锁下将 Runtime 标记为 Faulted，通知全部队列等待者，使其失败返回；后续请求不能再次进入同一执行器。
3. 对线程启动失败、执行异常、超时与完成同时发生的交错使用统一收尾逻辑，保证计数、状态与通知一致。
4. 停机顺序调整为：关闭 RPC 接纳 → 通知 Runtime 停止/取消排队 → 等待 RPC handler 退出 → 回收适配器与运行时。若 Stop 同时承担通知和等待，应拆成明确的两步接口。
5. 被挂住的执行仍需保留执行器/动态库的所有权，不能在算法线程仍使用时卸载动态库。
6. 宿主必须把 Faulted 转化为可观察、可恢复的进程故障：主生命周期收到故障后停止接纳、收敛 RPC，并在有界期限内以失败状态退出。不能只停止心跳后让活进程永久留在原地，也不能假设现有监督器会自动识别活进程内的挂死。
7. systemd/容器模式验证现有重启策略；manual 模式记录失败并由运维重新启动。具体退出期限在实现时与看门狗/停机配置统一，禁止无期限等待挂死线程。
8. 更新现有“超时释放槽后允许继续执行”的测试预期，与 IPlugin 默认串行合同一致。

### 5.4 回归测试与退出条件

- maxRunning=1 时，首任务超过执行时限后持续提交请求，Execute 实际调用次数不增加、并发峰值始终为 1。
- maxRunning>1 时，故障隔离后不得增加新的算法执行，已有执行结束不会恢复接纳。
- 一个运行任务和多个排队任务，超时后全部排队请求在有限时间内失败。
- 超时与正常结束竞争时，无计数下溢、重复归还或错误恢复。
- 有排队 RPC 和挂死执行时，宿主进程在验收期限内退出；普通停止与重复 Stop 仍正确。
- 进程重启生成新实例身份，能够重新注册和执行。
- 临时审查测试只作复现素材，正式用例必须断言正确行为，不能把“缺陷存在”的 PASS 当作验收。

## 6. Phase 4：执行实例校验

### 6.1 修改范围

- `src/common/Protocol/MasterWorker/worker_execution_v2.proto`
- `src/common/Protocol/WorkerPlugin/plugin_runtime_v2.proto`
- `src/master/Worker/WorkerClient.cpp`
- `src/worker/Task/WorkerExecutionV2Rpc.cpp`
- `src/worker/Plugin/PluginClient.cpp`
- `src/plugins/Core/PluginRuntimeV2Adapter.cpp`
- 相应协议合同、客户端、适配器及端口复用集成测试

### 6.2 实施方案

1. 两级 Calculate 请求增加 `expected_instance_id`，使用新的字段编号，不复用、修改已有字段编号。
2. Master 使用已预留 WorkerDispatchTarget 的 workerInstanceId；Worker 使用接纳时固定 PluginTarget 的 instanceId。发送前不得用目录中的新实例覆盖旧目标。
3. 接收端在进入 TaskService/PluginRuntime 前验证非空且与当前进程实例一致；失配或缺失均不执行算法。
4. 返回可机器判定的实例失配状态，不依赖解析中文 message。保持 protobuf 转换在适配层；内部使用现有或必要的领域状态表达。
5. 失配只结束本次调用，不透明改投新实例。清理目录/通道时仍匹配原目标身份，不能误伤已经注册的新实例。
6. PluginKey 校验可作为额外防线，但不是用来替代 instance_id。单次发送前 Probe 同样不能替代接收端校验。

### 6.3 兼容与发布约束

增加字段在 protobuf 编码层兼容，并不表示安全语义兼容：旧服务端会忽略新字段，旧客户端不会发送字段。

本批次采用停止接纳、处理在途任务、整套升级 Master/Worker/Plugin Host 后恢复服务的发布方式，不承诺新旧进程混部；新服务端必须拒绝缺失预期实例身份的执行请求。Standalone 与外部 Plugin Host 一并升级。

若后续要求滚动升级，需另行设计明确的能力协商与旧节点拒绝路由策略，不能在本批次静默回退为无实例校验。发行版本号在实施发布时按项目规则确定，本方案不提前修改 VERSION。

### 6.4 回归测试与退出条件

- Worker → Plugin：旧 model 实例被不同 PluginKey 的新实例复用 endpoint，旧请求失败，新算法执行次数为 0。
- Master → Worker：旧 Worker 目标遇到同端口新进程，任务不进入新 Worker 的 TaskService。
- 相同 PluginKey 的进程重启也必须拒绝旧 instance_id。
- 正确身份正常执行；缺失身份、错误身份明确失败。
- 替换后的新实例仍可正常执行，旧请求失败不驱逐新实例。
- 协议合同测试同步更新；整套新版本的分布式及 Standalone e2e 通过。

## 7. Phase 5：上报时效与投影所有权

### 7.1 A2：分离正常等待和失败退避

**修改范围：** `src/worker/Master/MasterSession.h/.cpp`、`test/worker/unit/MasterSessionTest.cpp`。

1. 使用明确的等待模式或失败状态区分两条路径。
2. 正常状态在“停止、dirty、心跳截止”时结束等待；dirty 上报不应导致心跳时刻不断后移。
3. 失败状态按截止时间退避，仅停机可以提前终止。成功后重置失败退避。
4. 保留 generation/fingerprint 处理，保证上报过程中再次变化不会被错误清除。
5. 删除或整合不再使用的等待方法，保持条件变量谓词与通知持锁纪律一致。

**验收：**

- 心跳周期设为数秒，成功上报后改变插件集合，更新在明显短于一个周期的期限内送达。
- 注册、删除、上报过程中再次变化都能收敛。
- 失败时持续 dirty 通知不能形成重试风暴。
- 正常等待和退避期间 Stop 都能及时结束。
- 用同步事件确认进入等待阶段，避免短周期测试掩盖时效问题。

### 7.2 B5：RuntimeDb 唯一 owner

**修改范围：** `src/master/Runtime/RuntimeDb.h/.cpp`、`src/master/App/MasterApp.cpp`、RuntimeDb 与 Master/Standalone 生命周期测试。

1. 对数据库路径建立稳定的独占锁文件，在删除数据库、WAL、SHM 或写元数据前取得非阻塞排他锁。
2. 持有锁的文件描述符覆盖 RuntimeDb 整个使用期；锁文件不在运行期间删除重建，避免不同进程锁住不同 inode。
3. 统一相对路径、绝对路径及可解析符号链接的路径标识，确保同一投影文件不会因路径写法不同绕过锁。
4. 区分“其他 owner 持锁”和“一般投影不可用”。前者作为启动冲突使该 App 启动失败；后者继续遵循投影失败不改变内存业务状态的既有原则。必要时引入类型化初始化结果，不能仅用 bool 混同两者。
5. 启动失败和 Close 只释放本实例资源，不删除其他 owner 的投影；进程崩溃由操作系统释放锁，遗留锁文件不等于仍有 owner。
6. 锁用于本机投影所有权，不扩展为分布式选主协议。

**验收：**

- 同配置重复启动失败后，首实例的 owner_pid、ready、Worker/Plugin 行完整不变，HTTP 仍可用。
- 不同端口共用同一 RuntimeDb 路径时，第二实例同样被拒绝。
- 同一路径的相对/绝对写法指向同一所有权。
- 第一实例正常退出或异常终止后，后续实例可取得锁并重建投影。
- 一般数据库写入失败仍不影响内存路由和任务结果。

## 8. Phase 6：架构检查与最终验收

### 8.1 A3 实施方案

修改 `scripts/ci/check-target-dependencies.py`、对应脚本测试和现有 CI 工作流：

1. 以当前 CMake 生产目标为准，删除过时目标名；明确检查哪些构建配置必须存在这些目标。
2. 至少覆盖 Master 不链接 Worker、Worker 不链接 Master、Plugin Runtime/宿主不反向链接 Master 或 Worker，并保留现有有效约束。
3. 保留 Standalone 正式组合两者和跨模块集成测试的合法例外，例外按目标类型明确列举。
4. 为每条禁链准备会失败的最小样例，补合法依赖及规则目标不存在的样例。
5. 若检查器只检查显式链接，应准确标注覆盖范围；验证传递依赖需读取配置后的 CMake 目标图，不能依赖文本子串匹配宣称完整验证。
6. 接入实际 CI 必经步骤。新增测试按现有 CTest 封装、module/layer 标签和命名规则注册。

### 8.2 每个实施 Phase 的验收门槛

- 新增或调整能检测本阶段行为的回归测试，不为头文件或实现形式本身编写测试。
- 对修改的 C++ 文件执行项目 clang-format，注释、错误信息和提交说明使用中文。
- 执行 `./scripts/build.sh debug` 与 `./scripts/run_tests.sh`，全部已有及新增测试通过。
- 编译无警告，或逐条记录已评估可接受的警告；检查 `git diff --check`。
- CMake/测试结构变化时同步维护必要脚本；不借机重构无关脚本。
- 阶段完成记录实际提交、测试命令、结果和剩余限制。验证未完成时不得标记完成。

### 8.3 最终发布验收

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug
./scripts/build.sh release
./scripts/run_tests.sh release
python3 scripts/ci/check-target-dependencies.py
git diff --check
```

同时覆盖分布式与 Standalone 的新协议执行链、插件故障退出/恢复、满载心跳和重复启动隔离。协议变更后验证匹配版本的完整组件组合；测试目标数量可能增加，不应硬编码仍为 55。

本轮只新增文档时不触发上述代码实施门槛；本方案文件本身只需完成内容、引用及格式检查。

## 9. 提交建议

| 提交主题 | 建议标题 | 验收重点 |
|---|---|---|
| Phase 1 | `fix(master): 修复并发通道淘汰的生命周期与实例隔离` | 共享保活、延迟失败精确清理 |
| Phase 2 | `fix(worker): 隔离计算接纳与控制面并发限制` | 满载心跳、限流不摘除 |
| Phase 3 | `fix(plugins): 统一执行超时隔离与队列停机语义` | 实际容量、排队收敛、进程恢复 |
| Phase 4 | `fix(protocol): 为两级执行请求增加实例身份校验` | 端口复用、缺失身份拒绝、整套升级 |
| Phase 5-A2 | `fix(worker): 恢复插件变化驱动上报并保留失败退避` | 变更时效与重试频率 |
| Phase 5-B5 | `fix(master): 为运行投影增加进程独占所有权` | 重复启动和锁释放 |
| Phase 6 | `test(architecture): 补齐目标依赖守卫与持续集成验证` | 违规样例必失败、合法例外通过 |

同一阶段可拆为多个保持构建和测试通过的小提交。Phase 4 的协议、客户端和服务端应作为同一部署单元；Phase 3 不发布仅补唤醒但仍允许超时执行重入的中间版本。

## 10. 回滚与完成标准

- 回滚代码前先停止新接纳并处理在途请求；本方案不授权自动重放失败任务。
- Phase 4 以匹配协议语义的整套 Master/Worker/Host 版本回滚，不能只回退某一级校验。
- Phase 3 回滚会重新暴露超时串行/队列问题，回滚期间须暂停故障插件接纳；不得以恢复服务为由继续允许同一挂死执行器重入。
- RuntimeDb 属于可重建投影；回滚不得触碰静态身份库 plugin.db。只有确认无存活 owner 后才允许重建投影。
- 阶段完成必须同时满足：对应问题正确行为已被正式测试覆盖、必要构建与回归通过、相关架构/参考文档已更新。
- 8 项全部达标后关闭本轮整改；范围外问题列入独立待办，由用户决定是否继续。

## 11. 实施记录

| 阶段 | 提交 | 验证结果 | 完成日期 |
|---|---|---|---|
| Phase 1 | `950b7dd` | Debug 55/55；ASan 客户端 9/9；格式与差异检查通过 | 2026-09-11 |
| Phase 2 | `8946db1` | Debug 55/55；满载与错误注入通过 | 2026-09-11 |
| Phase 3 | `94ef97e` | Debug 55/55；Runtime ASan；两类宿主退出重启通过 | 2026-09-11 |
| Phase 4 | `52ae06a` | Debug 56/56；两级真实端口复用通过 | 2026-09-11 |
| Phase 5-A2 | `61d111b` | Debug 56/56；时效与退避回归通过 | 2026-09-11 |
| Phase 5-B5 | `5e16b0f` | Debug 56/56；所有权与降级回归通过 | 2026-09-11 |
| Phase 6 | 本记录所在提交：`chore(ci): 基于实际依赖图守护架构并完成整改验收` | Debug/Release 各 57/57；双配置守卫与 ASan 通过 | 2026-09-11 |

### Phase 1 实际验证

- `./scripts/build.sh debug`：通过，无新增编译告警。
- `./scripts/run_tests.sh`：沙箱禁止端口监听；沙箱外重跑通过，55/55（88.21 秒）。
- 修改的 C++ 文件均执行 `clang-format -i`；`git diff --check` 通过。
- ASan 独立构建：

```bash
cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build/debug/conan_toolchain.cmake" \
  -DDCP_USE_CONAN=ON -DBUILD_TESTING=ON \
  -DCMAKE_CXX_FLAGS='-fsanitize=address -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address
cmake --build build/asan --target dcp_master_worker_client_test -j4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
  LSAN_OPTIONS=suppressions="$PWD/test/sanitizers/lsan.supp" \
  ctest --test-dir build/asan -R '^dcp_master_worker_client_test$' --output-on-failure
```

9/9 用例通过，覆盖跨线程淘汰后继续 RPC、旧条目延迟清理保留新条目、同端口不同实例独立缓存。
WorkerService 既有 `ConditionalInvalidationPreservesReplacement` 验证业务会话的条件失效。
ASan 插桩覆盖本项目客户端与测试；Conan brpc 依赖未重新插桩。
首次未抑制运行的 9 个断言全部通过，但 LSan 报告 brpc `Server::StartInternal` 的 keytable pool 保留分配。
依赖源码 `server.cpp:919–925` 和 `Join()` 明确说明该设计；正式抑制仅匹配该第三方启动栈，不关闭其他泄漏检查。
日志：`/tmp/dcp-phase1-build.log`、`/tmp/dcp-phase1-tests-unsandboxed.log`、`/tmp/dcp-phase1-asan-verified.log`。

### Phase 2 实际验证

- `./scripts/build.sh debug`：通过，无新增编译告警。
- `./scripts/run_tests.sh --regex 'worker_client|plugin_client|worker_app_lifecycle'`：3/3 通过。
- `./scripts/run_tests.sh`：沙箱外 55/55 通过（85.78 秒）。
- 修改的 C++ 文件执行 `clang-format -i`；`git diff --check` 通过。
- 真实 Worker 单槽执行由异步响应屏障占用，TTL 为 200ms，满载持续 1200ms，覆盖一次过期扫描；
  心跳、注册、Probe 成功，超额计算在 500ms 内失败，插件实际调用次数保持 1。
- 两级客户端注入 ELIMIT、EOVERCROWDED、EINTERNAL、EREQUEST、EEOF，验证不重试及分类；
  JobService 与 PluginService/TaskService 验证会话保留、目录保留、不可用状态及断链清理。
- 日志：`/tmp/dcp-phase2-build.log`、`/tmp/dcp-phase2-focused.log`、`/tmp/dcp-phase2-tests.log`。

### Phase 3 实际实现与验证

- Runtime 统一 Running/Faulted/Stopping/Stopped；删除 abandonedCount 和禁用看门狗时直接执行的独立路径。
- 实际执行与执行器/动态库寿命绑定；线程启动失败和实际完成归还槽位，故障不归还实际槽位。
- PluginShutdown 共享首次故障/停止截止时间；Runtime 库不终止调用进程。
  HostProcessExitGuard 仅由两类 main 引用，独立线程保障 Join、停止注册或析构卡住时失败退出。
- 新增 `plugin.shutdown_timeout_ms` 默认 5000、正数校验，以及人工恢复说明。
- 首轮 `./scripts/build.sh debug` 与 `./scripts/run_tests.sh`：55/55（96.97 秒）；最终线程启动检查后重新验收。
- ASan：沿用 Phase 1 的构建配置，`cmake --build build/asan --target dcp_plugin_runtime_test -j4`，
  `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 LSAN_OPTIONS=suppressions=$PWD/test/sanitizers/lsan.supp ctest --test-dir build/asan -R '^dcp_plugin_runtime_test$' --output-on-failure`，通过。
- 回归覆盖多槽峰值、故障后拒绝、队列收敛、完成/超时竞争、禁用看门狗后的停止、重复停止期限。
- 真实子进程覆盖两类 main：永久挂死模型默认 5 秒退出码 2；Host 看门狗故障后退出码 2；
  排队 RPC 失败返回、同端口重启后新 instanceId、无负载停止退出码 0。
- `dcpctl --foreground` 两类 Host 退出码 2 原样传递测试通过；打包测试检查 `Restart=on-failure`。
  未实际部署或启动宿主机 systemd 单元，本轮仅验证交付模板、命令链和真实宿主进程。
- 首次 Host 子进程夹具缺少必填 display_name，已修正测试包清单。
- 日志：`/tmp/dcp-phase3-build.log`、`/tmp/dcp-phase3-tests-final.log`、`/tmp/dcp-phase3-asan-tests.log`。

Phase 3 最终验收：`./scripts/build.sh debug` 无新增告警；`./scripts/run_tests.sh` 55/55（96.22 秒）；Runtime ASan 通过。所有修改的 C++ 均经 clang-format，`git diff --check` 通过。

### Phase 4 实际实现与验证

- 两级 expected_instance_id 分别使用字段 3/2，响应 error_code 使用字段 4；默认值保留普通成功/失败合同。
- 适配器在业务入口前拒绝缺失或错误身份；客户端只发送已固定的目标身份，不重新选路或重放。
- Plugin 缓存按 endpoint/instanceId 分键，失败按条目身份清理；删除 PluginService 计算失败后的 endpoint 清理路径。
- 新增跨模块正式客户端/适配器集成目标 `dcp_master_execution_instance_test`，覆盖两级端口复用、相同与不同 PluginKey、
  旧 Plugin 失配保留新目录、旧 Worker 失配不执行算法以及正确身份成功执行。
- 端口切换测试以 Probe 确认新实例接管连接后检查执行错误码；不使用 Calculate 重试等待就绪。
- 缺失/错误身份零执行、协议字段编号、旧 Worker 失配保留新会话均有回归。
- `./scripts/build.sh debug` 通过，无新增告警；修改的 C++ 均经 clang-format，`git diff --check` 通过。
- 定向测试与完整测试日志：`/tmp/dcp-phase4-reuse.log`、`/tmp/dcp-phase4-tests.log`。
- 已在架构及参考文档记录整套升级/回滚，不混部、不调整版本、不部署。

Phase 4 最终全量验收：`./scripts/run_tests.sh` 56/56（97.44 秒），包括分布式、Standalone 和两级真实端口复用。

### Phase 5-A2 实际实现与验证

- 删除未使用的 WaitInterruptibly 与共用 waitDuration；正常等待响应 dirty、停止和独立心跳截止时间。
- 失败退避仅响应停止，从心跳周期开始指数递增（上限维持 8 倍），成功后重置。
- 保留 generation/fingerprint，上报过程中变化在下一轮立即捕获；dirty 成功不刷新心跳期限。
- `./scripts/build.sh debug` 无新增告警；`./scripts/run_tests.sh --regex master_session` 通过。
- 新增/删除在 3 秒心跳周期下 300ms 内上报；覆盖上报中再变化、连续变化不推迟心跳、dirty 下退避间隔、两类等待停止。
- 修改 C++ 经 clang-format，`git diff --check` 通过；日志为 `/tmp/dcp-phase5-a2-build.log`、`/tmp/dcp-phase5-a2-tests.log`。

Phase 5-A2 全量验收：`./scripts/run_tests.sh` 56/56（83.02 秒）。

### Phase 5-B5 实际实现与验证

- RuntimeDb::Initialize 返回 kReady/kOwnerConflict/kProjectionUnavailable；MasterApp 仅在 owner 冲突时拒绝启动。
- 路径绝对化、weakly_canonical 解析已有符号链接，稳定 `.lock` 文件以 `flock(LOCK_EX | LOCK_NB)` 锁定；
  取得锁后才删除 DB/WAL/SHM。RAII 描述符使用 O_CLOEXEC，投影不可用时继续持锁，Close 先关 SQLite 再释放锁。
- 元数据初始化失败路径先析构 statement 再关闭 SQLite，避免未结束语句阻止关闭。
- `./scripts/build.sh debug` 无新增告警；`./scripts/run_tests.sh --regex 'runtime_db|worker_service|master_end_to_end'` 3/3 通过。
- 回归：相同、相对/绝对及符号链接路径，持锁后初始化失败、写入失败、正常退出接管、SIGKILL 后跨进程接管、CLOEXEC；
  相同配置和不同端口的第二个 Master 启动失败，首实例元数据、Worker/Plugin 行及 HTTP 保持正常；普通投影不可用仍启动，写入失败不改变路由。
- 修改 C++ 经 clang-format，`git diff --check` 通过；日志 `/tmp/dcp-phase5-b5-build.log`、`/tmp/dcp-phase5-b5-focused.log`、`/tmp/dcp-phase5-b5-tests.log`。

Phase 5-B5 全量验收：`./scripts/run_tests.sh` 56/56（102.12 秒）。


### Phase 6 实际实现与验证

- 架构守卫使用配置后 CMake Graphviz 图遍历直接及传递依赖，新增 `--build-dir`，默认 `build/debug`。
- 必需生产目标缺失、生成失败、读取失败、非法图均失败退出；不回退源码子串猜测。
- 覆盖 Master/Worker 双向禁链、Runtime/两类宿主反向依赖，以及 Worker 对 SQLite 的禁链；
  Standalone 和跨模块测试按目标身份允许组合，生产目标经过测试目标的禁链仍会被拒绝。
- 新增 `dcp_scripts_target_dependencies_test`，8 组测试枚举直接/传递禁链、合法组合、每个目标缺失及工具失败。
  Debug/Release CI 在构建后运行对应目录的检查器，失败阻断流水线。
- 最终复核统一两类 main 和独立监视线程的超期日志/失败退出路径，日志尽力非阻塞写入，避免输出管道满阻止失败退出。
  Release 首轮加固编译发现 `write()` 返回值未处理，已修正宿主日志和 RuntimeDb 子进程测试通知，保留 `-Werror`。
- `./scripts/build.sh debug`、`./scripts/build.sh release` 最终均通过，构建日志无编译 warning/error。
- 两个配置的 `python3 scripts/ci/check-target-dependencies.py --build-dir build/<debug|release>` 均通过。
- 修改的 48 个 C++ 文件通过 `clang-format --dry-run -Werror`，`git diff --check` 通过。
- 最终 ASan 构建及测试：

```bash
cmake --build build/asan --target dcp_master_worker_client_test dcp_plugin_runtime_test dcp_master_execution_instance_test -j4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
  LSAN_OPTIONS=suppressions="$PWD/test/sanitizers/lsan.supp" \
  ctest --test-dir build/asan -R '^(dcp_master_worker_client_test|dcp_plugin_runtime_test|dcp_master_execution_instance_test)$' --output-on-failure
```

3/3 测试目标通过（1.57 秒）；第三方 brpc 的定向 LSan 抑制与未插桩范围沿用 Phase 1 说明。

### 最终行为证据索引

| 问题 | 正式回归证据 |
|---|---|
| B1 通道保活 | WorkerClientTest 受控淘汰、迟到失败和实例缓存隔离；最终 ASan |
| A1 控制面容量 | WorkerAppLifecycleTest 屏障满载超过 TTL，心跳/注册/Probe、快速拒绝；两级客户端错误注入 |
| B2 故障与排队 | PluginRuntimeTest 多槽峰值、队列收敛、故障后拒绝、完成/超时竞争；最终 ASan |
| B4 有界停机 | PluginRuntimeTest 重复 Stop；ModelHostWorkerRegistrationTest 两类真实挂死宿主、默认 5 秒、退出码、新 instanceId；dcpctl 前台退出码 |
| B3 实例校验 | ExecutionInstanceTest 两级真实端口复用；适配器空/错/正确身份及条件失效；分布式和 Standalone e2e |
| A2 变化上报 | MasterSessionTest 增删时效、上报中变化、独立心跳、持续 dirty 退避、两类停止 |
| B5 投影所有权 | RuntimeDbTest 路径别名/锁/异常接管；MasterEndToEndTest 第二 owner 拒绝且首实例 HTTP 与数据不变 |
| A3 架构约束 | test_target_dependencies.py 全部禁链及工具失败；Debug/Release 实际图检查 |

### 范围外测试风险与验收限制

最终首次 Debug 全量运行出现两项既有测试偶发失败，两文件相对审查基准均未改动：

- **P2，测试时序**：`RegistrationSessionTest.StopDuringInitialRegisterLeavesNoThread` 启动 Stop 线程后立即释放注册屏障，
  未确认 Stop 已进入停止状态，因此 Start 可以先成功返回。影响为全量测试偶发失败；建议后续用受控停止状态屏障消除竞争。
- **P2，测试端口**：`StandaloneAppLifecycleTest` 用已分配控制端口加一作为 Worker 端口，未探测该端口，
  此次确实遇到 listen 失败。影响为全量测试偶发失败；建议后续为 Worker 独立分配并协调端口。

上述事项未扩大修改，供用户决定是否后续处理。失败记录不以重跑结果抹除。
未实际部署或启动 systemd；已验证 `Restart=on-failure` 模板、真实宿主子进程及前台退出码。
Release 主业务、分布式/Standalone e2e 使用 Release 构建目录；既有 package_install 脚本仍验证 Debug 打包产物。
未推送、部署或修改版本；执行协议须整套升级/回滚，禁止新旧混部与失败任务重放。

最终 Debug 全量：`./scripts/run_tests.sh debug` 57/57 通过（85.47 秒）。
最终 Release 全量：`./scripts/run_tests.sh release` 57/57 通过（81.40 秒）。
最终日志：`/tmp/dcp-final-{debug,release}-build.log`、`/tmp/dcp-final-{debug,release}-tests.log`、
`/tmp/dcp-final-{debug,release}-guard.log`、`/tmp/dcp-final-asan-{build,tests}.log`。
七个本地提交单元全部完成；原始审查报告内容保留，仅将 Markdown 换行尾空格改为反斜杠以通过空白检查；未将后续实施结果改写进原始证据。
