# 声学结果格式性能探针

本工具比较封存BTL1/BAC1与当前acoustic_raw_v1紧凑binary，并单列JSON文本成本。不运行物理求解或HTTP，不修改CMake，不覆盖历史证据。需要Linux、Python3、GCC13+、ar/nm/lscpu及正式Release依赖缓存。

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
- json可执行直接使用生产AcousticJsonWriter（空停止回调仅隔离codec成本），字段层级/实际网格/数值精度与生产一致；用完整JSON DOM消费并回填相同数值，包含其内存和解析成本。JSON单列到json_samples，不套BTL吞吐门槛。

硬门槛只覆盖逻辑TL不少于1MiB的binary编码/解码/总成本：同场景、同阶段、同分位p50或p95至少两轮退化超过5%返回1。context只披露且已计入total，不另套相对门槛。小样例稳定回退和大样例单轮回退完整保留。命令/输入错误返回2。

```bash
python3 -B test/scripts/test_acoustic_format_benchmark.py
```

输出保留build-manifest实际命令、CPU/内核/编译器、源码/库摘要、逐进程原始样本与summary。峰值VmHWM包含源数据、上一包与新包并存、回填、采样vector、解码临时；JSON还含消费端DOM，不能外推生产RSS硬限或证明零复制。

本轮功能冒烟位于build/verification/acoustic-two-format-performance-preflight与preflight-v2：主集合三driver各3场景、记录三driver各2场景只有1个计时样本，验证数值/工具接线与非法CLI，不能作为受控性能结论。此前dar1-20261102/performance-*报告属于48/32描述层历史，不作为新profile通过证据，保持原文。

这里没有物理求解、生产停止/时钟轮询、排队、HTTP/发送；固定记录逐条写的科学正确性由同native双writer测试覆盖。另测8192条Event270与32768条Arrival48：双方保活同一固定Record输入，每轮旧BAC按封存列名/分组重新构造合成列，新binary/JSON仅借用span；prepare_ns单列，encode/decode分别计时，total还包含旧列及元数据析构。新binary逐条固定写，JSON使用生产writer.Record；每个decoder回填相同具名记录，所有字段在计时前逐一核对。记录场景单列record_samples，并报告实际条数与逻辑记录字节。旧通用列少量说明元数据使用固定native单位标签，未宣称完整原核Build或真实事件追加已经测量。不能把少返回结果、删字段或降低检查计为收益，也不能宣称端到端提速。

## 仅记录补测与原TL证据关联

发现原记录循环曾在计时外一次转列，旧record total只能解释为context＋纯codec＋回填，不能用于完整流程比较。原始报告与各encode回退原文保留，仅修正记录探针且其他摘要保持相同时，可以关联原TL证据；任何生产源码或库摘要变化都必须另选新目录重编全六driver并全量重测，不能沿用原TL通过结论。

```bash
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-two-format-20261102T112208Z/performance-records \
  --records-only --compile-only

# root确认CPU安静后执行；省略reference-summary会在写入前失败。
python3 -B test/FastAcoustic/performance/run_format_benchmark.py \
  --build-dir build/release --baseline build/verification/dar1-20261102 \
  --output build/verification/acoustic-two-format-20261102T112208Z/performance-records \
  --records-only --reference-summary build/verification/acoustic-two-format-20261102T112208Z/performance/20261102-205705-summary.json \
  --run-only --cpu 0 --rounds 3 --iterations 200
```

只重编/运行三个record driver。引用报告必须完整通过成对TL样本校核，保留其真实门槛失败，不允许空选择；同CPU/轮次及原manifest校核通过后，才允许测量。除批准修改的RecordFormatBench.cpp外，原TL/生产源码及库必须与原证据相同。
新报告精确记录原summary和原manifest的路径、SHA256，沿用原TL/主JSON样本，只替换新报告的record_samples；原文件不变。实现标签dar1是历史可执行名称，在本轮表示acoustic_raw_v1，不能理解为线上仍有DAR1头/目录。

本轮最终证据为build/verification/acoustic-two-format-20261102T112208Z/performance-final/20261102-221320-summary.json：最终冻结源码下重新编译六个driver，在CPU0完成全量三轮，吞吐门槛通过。逐阶段p50/p95、字节数和RSS见同目录final-results.md与phase-results.csv；gate-decision.json独立复判，post-measurement-audit.json确认测后13项源码/库摘要未变。此前performance中的三轮和performance-records中的功能冒烟均保留，分别属于旧源码摘要或非受控样本，不能替代最终批次验收。

最终结果并非所有场景更快：3×5 TL由132B降至120B，但包含请求解释的total p50增加239—553.5ns；Event/Arrival逐条编码三轮稳定回退，计入旧列整理与析构的记录total三轮改善。JSON文本/DOM成本单列，不宣称物理求解或端到端提速。
