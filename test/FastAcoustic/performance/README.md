# 声学结果格式性能探针

本工具比较封存BTL1/BAC1与当前acoustic_raw_v1紧凑binary。当前不再提供声学JSON结果driver；请求输入与统计报告仍使用JSON。不运行物理求解或HTTP，不修改CMake，不覆盖历史证据。需要Linux、Python3、GCC13+、ar/nm/lscpu及正式Release依赖缓存。

当前binary保留精确计长和一次预留，编码阶段不回解码自产正文；消费阶段仍完整解码并回填。增量扩容候选因下述实测回退已放弃。下述历史报告保留当时实现与结论，不能替代当前版本重测。

基线目录要求：baseline-source保留切换前完整resources/fastaf及旧Plugin/codec源码（包含当时dirty版本）；baseline-manifest.json记录可git show的旧提交；baseline-artifacts/release/compile_commands.json保留真实参数；baseline-rebuild/libbaseline_codec.a必须从封存源码fresh重编，实际命令见baseline-rebuild-commands.json。不能将旧二进制当成源码可重建证明。

先由正式入口完成当前Release构建。独立编译到新证据目录：

```bash
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-two-format-performance-<唯一批次> --compile-only
```

根Agent协调无其他CPU密集任务后，以同目录运行（默认固定允许集合中首CPU，可用--cpu指定）：

```bash
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-two-format-performance-<唯一批次> --run-only
```

默认3轮交错，每进程16次预热，大样本每路径200次、小样本4000次。--rounds至少3、--iterations至少20。编译/运行均持正式缓存读租约，源码/头/静态库摘要变化后拒绝使用旧driver；应重新选择新目录编译。

- small：3×5 TL，旧BTL1为132B，新binary恰好120B，单列固定成本。
- large：512×512 binary64 TL=2MiB，比较同数值、完整长度/有限值检查及回填目标。
- multiple：相同2MiB TL、2MiB复数float32源场及相同六坐标/频率/权重数组。旧BAC拥有通用列，新binary借用源数组；初始数组由旧侧move接管，不人为增加旧夹具副本。
- 请求解释context_ns独立记录，并计入每次total_ns。旧侧只做旧消费者实际所需JSON解析/网格读取，不强加新ResultParts语义；新侧ReadRequestContext解释已发送请求。不得省略新增请求成本后宣称总体提速。
- encode/decode分别测量；decode包含交付相同TL/源场的回填。旧BAC解码拥有vector再move/swap，新binary借用正文后复制到相同逻辑目标，不能把局部所有权转移成本当作纯memcpy对比。
- prepare是单独的合成数组整理探针：同量raw数组保活时，旧通用列复制一次后move，新固定上下文与span借用。未运行完整原核Build转换，几十纳秒新值接近计时固定成本。

硬门槛只覆盖逻辑TL不少于1MiB的binary编码/解码/总成本：同场景、同阶段、同分位p50或p95至少两轮退化超过5%返回1。context只披露且已计入total，不另套相对门槛。小样例稳定回退和大样例单轮回退完整保留。命令/输入错误返回2。

```bash
python3 -B test/scripts/test_acoustic_format_benchmark.py
```

输出保留build-manifest实际命令、CPU/内核/编译器、源码/库摘要、逐进程原始样本与summary。峰值VmHWM包含源数据、上一包与新包并存、回填、采样vector、解码临时，不能外推生产RSS硬限或证明零复制。

历史功能冒烟位于build/verification/acoustic-two-format-performance-preflight与preflight-v2：当时含JSON的主集合三driver各3场景、记录三driver各2场景只有1个计时样本，验证数值/工具接线与非法CLI，不能作为受控性能结论。此前dar1-20261102/performance-*报告属于48/32描述层历史，不作为新profile通过证据，保持原文。

这里没有物理求解、生产停止/时钟轮询、排队、HTTP/发送。另测8192条Event270与32768条Arrival48：双方保活同一固定Record输入，每轮旧BAC按封存列名/分组重新构造合成列，新binary仅借用span；prepare_ns单列，encode/decode分别计时，total还包含旧列及元数据析构。新binary逐条固定写；每个decoder回填相同具名记录，所有字段在计时前逐一核对。记录场景单列record_samples，并报告实际条数与逻辑记录字节。旧通用列少量说明元数据使用固定native单位标签，未宣称完整原核Build或真实事件追加已经测量。不能把少返回结果、删字段或降低检查计为收益，也不能宣称端到端提速。

## 仅记录补测与原TL证据关联

发现原记录循环曾在计时外一次转列，旧record total只能解释为context＋纯codec＋回填，不能用于完整流程比较。原始报告与各encode回退原文保留，仅修正记录探针且其他摘要保持相同时，可以关联原TL证据；任何生产源码或库摘要变化都必须另选新目录重编当前四个binary driver并全量重测，不能沿用原TL通过结论。

```bash
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-records-<唯一批次> \
  --records-only --compile-only

# root确认CPU安静后执行；省略reference-summary会在写入前失败。
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-records-<唯一批次> \
  --records-only --reference-summary build/verification/<同版本TL批次>/<原报告>-summary.json \
  --run-only --cpu 0 --rounds 3 --iterations 200
```

只重编/运行两个binary record driver。引用报告必须完整通过成对TL样本校核，保留其真实门槛失败，不允许空选择；同CPU/轮次及原manifest校核通过后，才允许测量。除批准修改的RecordFormatBench.cpp外，原TL/生产源码及库必须与原证据相同。
新报告精确记录原summary和原manifest的路径、SHA256，沿用原TL样本，只替换新报告的record_samples；原文件不变。若引用报告带有旧json_samples，会保留为historical_json_samples并明确标记历史来源，不表示当前JSON输出能力。实现标签dar1是历史可执行名称，在本轮表示acoustic_raw_v1，不能理解为线上仍有DAR1头/目录。

2026-11-02历史最终证据为build/verification/acoustic-two-format-20261102T112208Z/performance-final/20261102-221320-summary.json：最终冻结源码下重新编译六个driver，在CPU0完成全量三轮，吞吐门槛通过。逐阶段p50/p95、字节数和RSS见同目录final-results.md与phase-results.csv；gate-decision.json独立复判，post-measurement-audit.json确认测后13项源码/库摘要未变。此前performance中的三轮和performance-records中的功能冒烟均保留，分别属于旧源码摘要或非受控样本，不能替代最终批次验收。

最终结果并非所有场景更快：3×5 TL由132B降至120B，但包含请求解释的total p50增加239—553.5ns；Event/Arrival逐条编码三轮稳定回退，计入旧列整理与析构的记录total三轮改善。当时的JSON文本/DOM成本单列，历史样本保留；不宣称物理求解或端到端提速。


## 2026-11-03 生产编码链精简对照

本节记录取消JSON输出之前的binary实现对照，用于追溯放弃增量扩容的依据；后续源码变更不得沿用这批数据作为最新版本性能结论。JSON原型证据保留在证据根的json-comparison目录，原型没有成为最终生产能力。

新增 `EncodingBenchmark.cpp` 直接调用正式 `EncodeAcousticResult`，比较本轮开工时的精确预留实现与修改候选，
不使用 BTL1/BAC1 历史驱动。合成原核快照分别包含 8 MiB TL、131072 条 Event（35389956 字节正文），
以及 TL＋复场＋坐标（16793725 字节正文）。输入准备、独立 Decode、正文保存及逐次完整字节比对均在计时外；
测量只包含生产编码调用，保留一份参考正文，峰值 RSS 包含合成原核数组、参考正文与当前编码结果。
合成快照不运行物理求解，不能将这些数据外推到 HTTP、端到端或整个进程的内存上限。

本轮证据根为 `build/verification/acoustic-simplify-20261103-215334/`。
`baseline/` 保存开工时未提交源码与两份正式静态库，`baseline-manifest.json` 保存 SHA256；
`compile-baseline.json` 保存旧 driver 的完整编译命令。复现本轮对照需保留该证据根，并先完成当前 Release 构建：

```bash
python3 -B scripts/build/cache_lease.py --run build/release -- \
  python3 -B build/verification/acoustic-simplify-20261103-215334/run-comparison.py \
  --compile-new --run --rounds 3 --iterations 80 --cpu 0
```

该入口从正式 `compile_commands.json` 与 Ninja 目标链接闭包编译相同探针，
逐轮交错新旧独立进程，固定允许集合中的 CPU 0，保存每次原始样本、p50/p95、正文、SHA256 和完整命令。
测量前后核对新源码/库摘要，测量期间须暂停其它编译和 CPU 密集测试。
driver CLI 为 `<tl|events|multiple> <迭代数，至少20> <首次正文输出路径>`，参数不足、非法场景/迭代数和正文写出失败均已验证非零退出。

增量扩容候选的纠正口径结果保存在 `measure-20261103-220647/summary.json`：

| 场景 | 编码 p50 新/旧 | 编码 p95 新/旧 | VmHWM 旧 → 新 |
|---|---:|---:|---:|
| TL | 1.035 | 1.055 | 29524 → 29484 KiB |
| Event | 2.730 | 2.532 | 110400 → 167944 KiB |
| 多结果 | 6.233 | 5.516 | 54140 → 78564 KiB |

各值取三个独立进程结果的中位数；所有新旧正文逐字节一致。Event 与多结果有明显时间及内存回退，
因此恢复精确一次预留，未以减少源码换取这项退化。`incremental-candidate/` 保留被拒绝候选源码、库、driver 和命令。

首轮 `measure-20261103-220313/` 使用 `getrusage.ru_maxrss`，受到启动器父进程历史高水位影响，
其内存值不作结论；限制记录在 `measurement-limits.txt`。后续改为当前地址空间的 `/proc/self/status` `VmHWM`，
同时让启动器流式计算 hash、用 `cmp` 比较正文，避免启动器自身持有整包。

最终恢复精确预留后的三场景结果保存在 `measure-20261103-221259/summary.json`；
仍取三轮 × 80 次独立进程 p50/p95 的中位数：

| 场景 | 正文字节 | p50 旧 → 新（ms） | p95 旧 → 新（ms） | VmHWM 旧 → 新（KiB） |
|---|---:|---:|---:|---:|
| TL | 8388608 | 0.526833 → 0.467930 | 0.769568 → 0.676703 | 29524 → 29556 |
| Event | 35389956 | 13.755140 → 13.974046 | 16.451768 → 16.038759 | 110352 → 110348 |
| 多结果 | 16793725 | 1.410159 → 1.604173 | 1.940838 → 2.009679 | 54124 → 54080 |

多结果首批 p50 增加 13.8%，逐轮旧值从 1.323 ms 漂移至 1.562 ms、新值约 1.60–1.66 ms；
因此未将首批解释为总体提速或稳定回退。核对该场景计长与复制路径恢复原实现后，
增加独立五轮 × 200 次多结果复测，反转首轮新旧顺序，并穿插三轮 × 80 次同一个旧 driver 的配对控制：

```bash
python3 -B scripts/build/cache_lease.py --run build/release -- \
  python3 -B build/verification/acoustic-simplify-20261103-215334/rerun-multiple.py
```

复测记录于 `multiple-repeat-20261103-221519/summary.json`：

| 对照 | p50 前者 → 后者（ms） | p95 前者 → 后者（ms） | VmHWM 前者 → 后者（KiB） |
|---|---:|---:|---:|
| 旧 → 新，多结果五轮 | 1.369335 → 1.335954 | 1.861028 → 1.734900 | 54072 → 54096 |
| 旧 → 旧，配对控制三轮 | 1.312072 → 1.345051 | 1.922248 → 1.932172 | 54136 → 54144 |

五轮中新版本 p50 均低于配对旧版本，中位数相差 −2.44%，p95 相差 −6.78%；
同旧版控制的 p50 单对差异约 −7.3% 至 +8.6%，说明此环境存在进程间波动。
最终结果消除了增量扩容的倍数级回退，峰值 RSS 与开工基线基本持平；本轮不宣称总体加速。

上述最终两批正文全部逐字节一致，独立 Decode 通过；计时前后源码、库摘要一致。
`final-candidate/` 封存最终源码、两份库、driver 与编译/运行命令；
`final-post-measurement-audit.json` 保存测后源码/库、driver、结果摘要与封存文件 SHA256。
