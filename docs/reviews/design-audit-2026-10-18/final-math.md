# FastAcoustic 整改后的逐实体复核

> 范围说明：本报告是外部copy边界修正前的历史复核，不能代表撤回后的全量源码。当前范围见[外部副本边界修正](external-copy-boundary.md)；数学内核修改已撤回，DCP独立行为按新验证记录验收。

本补充只记录本轮实施后新增或改变的数学实体，不改写初始审查台账。事实源为
`build/verification/design-remediation-2026-10-18/final-inventory/delta-stable-math.jsonl`。
最终差异 715 个实体全部按 `symbol_id` 记入 [final-math-ledger.jsonl](final-math-ledger.jsonl)：
237 个非形参实体（含 23 个新/变类型、71 个字段）及 478 个形参，缺失、重复均为 0。
形参同时列出具体语义、类型、所属 API 和声明/实现位置；前置声明与定义中的不同名字均保留。

## 职责迁移及保留理由

| 原结构/接口 | 最终职责及必要不变量 |
|---|---|
| `RayInit/Update/Terminate`、积分/限步/反射的参数串 | `RayTrace` 借用同一只读环境，拥有四个独立分段游标和前后边界法距；`Init → Update → Terminate` 维护同一根声线。边界范围由准确段推导，删除重复范围缓存及六个 `thread_local` 地声值。 |
| `InfluenceRayInfo`、`Init_Influence/Step_Influence` | `RayInfluence` 构造即建立有效源点/束状态，拥有真实跨步相位、法向、复平方根分支和接收游标；借用同一 `RayTrace` 与输出。频率/角频率等固定数学量不再由每层重复传入；删除只写的源位置、密度和未读复束常数。 |
| 几何贡献的幅相/索引参数串 | `RayContribution` 是接收点上的真实传播贡献，含实际接收/轨迹索引及高精度幅相，并实现 `Pressure`。幅度 A 与权重 w 分开：相干为 A·w，非相干为 A²·w，不能提前合并。只在既有 Arrival/声压存储边界转 float。 |
| 二分搜索的源/接收/括区重复实参 | `ReceiverEigenSearch` 固定源、距离、深度三个索引，物理坐标从同一环境读取；拥有本接收点括区与解集合。细化成功返回解值，无解返回缺失。Eigen-only 保留真实可达/束宽检查。 |
| `Compute_N_R_IR` 三个输出引用 | 返回同一个 `NormalIntersection`：法向有符号距离、水平交点、真实接收左端索引；首点前 -1 防止旧夹 0 丢首点。 |
| `h_del` 四个输出引用 | `AdjacentSecants` 返回两相邻 `SecantInterval` 的真实区间宽度/复割线斜率；保留非均匀轴端点导数公式。 |
| 半空间/滤波/特征表的同型实参 | 分别复用已有 `HSInfo`、`GaussianGrid`、`PhenomenonRange`；没有新增 Manager、转发包装或仅为参数数量构造的袋。 |
| `paramsBase/outputBase`、统一空钩子 | 具体模块按值组合；删除空 Init/Preprocess、空虚析构及 Eigen 准备/清理的未读 `parameters&`。真实默认、单位转换、容量预分配和模型复用前清理保留。 |
| 多个裸拥有数组/子对象 | 独占环境、输出、声线、Arrival、Eigen 缓存改用 `unique_ptr`；`RayResult::Ray` 只借用同一 `RayInfo::RayMem`，复制显式禁止，任务组实际排空先于释放。 |

`CRCI` 删除未读深度、参考频率、弛豫时间及 `parameters.ft`；SSP 删除未读频率传递；
`CSpline/PCHIP` 的点数从实际向量派生；样条求值一次返回值、一阶、二阶导数。
未实现的 Analytic 空模型删除，未知插值明确失败。正式 JSON 名称、单位、有效物理能力和 BTL1 布局保留。

## 数值及边界行为

- PG04：Cerveny 从首积分线段起处理 `(rA,rB]` 内的实际接收点，跨过末点先累加再停止；单点、双点、非均匀轴及步长内近源点均有回归。
- 事件材料：halfspace/grain 按长/短格式选择准确分段或全局声明；vacuum/rigid 不读取无效材料字段。32 组合用不同全局、首段、第二段、另一侧哨值核对来源，避免默认填零掩盖错误选择。
- `AddArr` 保留 double 幅度的容量筛选、相位判据和原 float 存储/合并时点；新增真实恒速 `EigenArrivals` 检查直达到达时间及裁剪轨迹。
- 删除无正式消费者的旧导出、复制 getter、`Field_output/create`、空基类等以消除其缺陷路径；不增加历史签名兼容分支。

## 验证证据与边界

- 数学批初轮五目标正式构建成功；核心、线程池、执行器 3/3 通过，核心含新增近源、材料、贡献公式和真实到达回归。
  见 `build/verification/design-remediation-2026-10-18/math-final-build.log` 与 `math-final-tests.log`。
- 串行参考 36 组新旧输出逐字节相同，最大绝对差 0：六束/宽度 × 四 SSP 的 coherent 24 组，加各束 I/S 的 12 组。
  见 `support-math-after/manifest.json`。这证明该范围职责迁移的数值等价，不是对全部科学模型的独立数学证明。
- 19 个原核 TU 的真实编译参数语法检查及 libclang18 解析均无错误；最终 AST 由独立 inventory 再解析，并与上述台账逐 ID 对账。
- LLVM18 格式检查覆盖 44 个改动 C++/头文件，使用 `scripts/verify.py format`，不改无关文件；差异检查通过。
- `scripts/verify.py tidy --mode debug` 实际运行全部 19 TU，首轮识别 8 个阻断：两死存储及遗漏的宽度/曲率/边界枚举分支。
  针对性修复后受影响四 TU 重验通过；最后空钩子删除另对 `bhc_interface.cpp` 复验通过，当前阻断项为 0。
  日志在 `build/verification/fastaf-remediation/math-tidy-19-initial.log`、`math-tidy-repaired-4.log` 和 `math-tidy-final-bhc.log`。
  原核命名/函数规模等非阻断提示保留；没有关闭诊断、添加 NOLINT 或削弱测试。

最后 tidy 修复及空钩子清理后的统一重建/运行结果由主线程最终验收记录承接，不用前一快照的通过替代它。

## SP14：验证入口漏掉受维护数值源码

P2，范围缺口已由真实失败确认并实施最窄修复。原 `scripts/verify.py` 的选择根及头过滤不含
`resources/fastaf`：显式选择退出 2，`--all` 静默遗漏该维护副本，无法用既有入口完成本次静态验收。

修复将一份 `SOURCE_ROOTS` 同时用于显式选择、`--all` 和 tidy 头过滤，仅加入 `resources/fastaf/`。
其它 resources 子树、相似前缀目录、生成 Proto、越仓库外链继续拒绝。范围、拒绝及过滤锚点回归已加入
`test/scripts/test_verify.py`，`dcp_scripts_verify_test` 实际 1/1 通过。
原拒绝与新范围证据分别为 `math-tidy-entry-initial.log`、`verify-range-contract.log`。
