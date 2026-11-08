# FastAcoustic 生产CBOR性能对照

2026-11-05。本目录是测试工具，直接调用当前生产的EncodeFastAcousticCbor和独立CBOR reader，
与Git提交b89bf3d9的冻结raw实现对照。当前只保留这一条CBOR执行路径；
早期原型编码器、独立原型解析器及未使用后端分支均已退役，不注册到生产目标。

## 当前结论

2026-11-06用户已接受大Event完整路径性能例外，将该操作允许增量从20ms改为60ms。
以现生产版本冻结的5轮样本重判，10场已验收：9项按原门槛通过，1项按已批准的例外接受。
Event131072条Full p95为raw33.105ms、CBOR77.440ms，增加44.335ms；新上限93.105ms，余量15.665ms。
其编码增量14.652ms及全部场景的编码/独立解码内存仍按原门槛通过。

新验收证据在build/verification/cbor-phase1-20261105/production/accepted-event-full-60ms-20261106/，
acceptance-summary.json记录新规则和结果，evidence-integrity.json确认400份原始样本及旧JSON未改。
测量仍来自coarse-reserve-final/；该目录保留原20ms规则下9/10结论，不覆盖历史、未重跑或选择新轮次。
接受例外不是性能提升或长尾已修复；工作区未发布或部署。

## 方法、门槛与规模

使用Release、相同编译器与-O3 -DNDEBUG -fPIC，本轮编译器为g++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0。
生产输出按C++17编译，独立reader及性能消费者按C++20编译。
TinyCBOR固定为0.6.0静态/PIC，使用公开encoder/writer/parser API，
不手写CBOR头，不访问私有实现。

固定逻辑CPU0，五轮交错raw/CBOR进程，每轮20次预热、200次采样；
每个场景、后端、操作保留1000个样本。p95采用nearest rank，不修剪样本或挑选较好轮次。
生产/probe编译在采样前结束；root专项编译/回归限定CPU1–11，正式采样时root仅更新文档与读取证据。
gate-config.json / run-config.json记录本轮实际背景，不声称整机绝对空闲。

编码与完整编解码分别按下列规则判断：

- 旧正文≥1MiB，或Event/RayPoint/Arrival等记录≥4096条：通常CBOR p95最多增加20ms。
- 仅大Event的完整编码、解码及全量回填full p95，经用户批准允许增加60ms；其encode仍为20ms。
- 更小结果：raw p95<1ms时最多增加1ms；raw p95≥1ms时仍最多为raw的1.2倍。
- 编码与独立解码分别检查VmHWM：大结果最多1.1倍；小结果最多增加2MiB。
- 连续TL/field数组不把标量个数当记录数，仅按旧正文大小分类。

encode只编码；view为编码后建立借用视图；full为编码、解析和相同目标的完整回填；
decode在不创建原核、不执行编码的独立进程中读取已生成正文并完整回填。
view/decode时间是补充项，不能冒充完整编解码。VmHWM来自/proc/self/status。

编码两侧保留同一只读原核快照、raw参考正文、参考结果及各自的编码参考正文。
Event双方回填相同EventRow和组终点；Other双方回填相同vector<double>及维度/分组元数据。
Other两侧先按总标量数reserve，连续数组共用同一个按值AppendNumeric，
以相同逐段resize/复制顺序回填；记录保留各格式实际需要的行/列读取。
准备和科学比对在计时外，输出所有权相同；不以原核求解时间掩盖序列化差异。

TL大组为[1024,1024]，多结果大组为同一网格的TL、单频单源complex-float32原场及坐标。
RayPoint和Arrival的131072指记录条数，**不是131072条声线，也不是字节数**；
记录分属129个声线/接收组，包含空组和跨块分组。
最大实测旧Event正文35389960B，约33.8MiB。
这些是合成只读结果快照，用于隔离序列化成本，不是150–250km真实海域求解或声线收敛测试。

## 最终五轮结果

1000μs=1ms。每行独立判断，不用其他场景的收益抵消失败。

| 场景与规模 | 编码 raw / CBOR p95 μs | 完整 raw / CBOR p95 μs | 完整增量 μs | 验收 |
|---|---:|---:|---:|---|
| Event 4096条 | 413.737 / 397.779 | 1776.572 / 2389.612 | +613.040 | 通过 |
| Event 131072条 | 25096.637 / 39748.557 | 33104.898 / 77439.748 | +44334.850 | 接受（60ms例外） |
| TL 15网格单元 | 0.031 / 0.238 | 0.107 / 1.479 | +1.372 | 通过 |
| TL 1048576网格单元 | 1884.786 / 839.968 | 15966.278 / 25209.878 | +9243.600 | 通过 |
| TL+source_fields+coordinates 15网格单元 | 0.168 / 0.582 | 0.437 / 5.379 | +4.942 | 通过 |
| TL+source_fields+coordinates 1048576网格单元 | 4768.980 / 5397.865 | 10692.487 / 21669.751 | +10977.264 | 通过 |
| RayPoint 4096条记录 | 53.116 / 67.678 | 441.339 / 608.140 | +166.801 | 通过 |
| RayPoint 131072条记录 | 2899.491 / 4454.214 | 5216.325 / 7061.494 | +1845.169 | 通过 |
| Arrival 4096条记录 | 68.483 / 23.662 | 61.117 / 305.213 | +244.096 | 通过 |
| Arrival 131072条记录 | 2538.426 / 2870.854 | 5413.751 / 5371.101 | -42.650 | 通过 |

| 场景与规模 | raw / CBOR正文 B | 编码VmHWM倍率 | 独立解码VmHWM倍率 |
|---|---:|---:|---:|
| Event 4096条 | 1106440 / 1107197 | 1.01024 | 1.00210 |
| Event 131072条 | 35389960 / 35411085 | 0.99971 | 0.99971 |
| TL 15网格单元 | 120 / 210 | 1.00977 | 1.00263 |
| TL 1048576网格单元 | 8388608 / 8388705 | 1.00165 | 1.00036 |
| TL+source_fields+coordinates 15网格单元 | 1389 / 1649 | 1.02049 | 1.04770 |
| TL+source_fields+coordinates 1048576网格单元 | 16794685 / 16794961 | 0.99988 | 0.99978 |
| RayPoint 4096条记录 | 461340 / 461661 | 1.02343 | 1.01993 |
| RayPoint 131072条记录 | 14682652 / 14687562 | 1.00223 | 1.00069 |
| Arrival 4096条记录 | 197128 / 197396 | 1.02951 | 1.01560 |
| Arrival 131072条记录 | 6291976 / 6297236 | 1.00364 | 1.00257 |

当前报告包括p50、p95、每轮p95、完整原始样本、正文大小、VmHWM与实际规模：
Event为coarse-reserve-final/event-4096/与event-131072/，
Other为coarse-reserve-final/other/*-summary.json和summary.json。
每个子进程断言实际记录/网格数与配置一致；独立解码没有先编码再释放原核造成的历史高水位。

## 正确性与工具验证

Event的0、31、4095、4096、4097、131072条六组，和Other的16组
（TL、多结果各15/1048576网格，RayPoint/Arrival各0、31、4095、4096、4097、131072条记录）
全部通过科学值、精度、元数据、分组、空块、跨块、NaN/负零语义及失败恢复对照。
精确额度、少一字节额度、取消异常原样传播、截断、尾随及错误profile/标签也有实际验证。

固定cbor2==5.6.5纯Python后端与cbor-x==1.6.9标准Node入口独立核对六组生产Event，
40列、NaN、负零、有符号数、普通事件frequencyIndex=-1及组终点一致。
Event没有float32列，此项不代替float32跨语言或所有11类结果验证。
float32/float64小端标签分别为85/86，int32/uint32/uint8分别为78/70/64。

test_tools.py实跑5项测试，通过；其中Other覆盖5项CLI非法选择/规模/CPU和2项二进制非法分支，
共7个负例，确认失败不会写出结果报告。工具测试通过不代表性能门槛通过。
生产原核、插件生命周期和Sanitizer回归证据另见仓库docs/verification.md。

raw原核及旧codec只从Git快照构建，准备脚本逐个核对Git blob。
旧协议命名空间/Options仅在隔离测试中重命名以避免ODR冲突，原核类型与布局不改。
生产与基线原核源文件逐文件一致，双方借用同一原核实现；CBOR从原核直接编码，
没有先编码raw再转换。输入Request.json与b89bf3d9一致，摘要在production/input-proof.json。

## 容量修正与保留的失败

最初多结果大组先写8MiB TL、再写8MiB原场，最后约17KiB坐标触发string从16MiB扩为32MiB，
复制期间有效页重叠，编码VmHWM为raw的1.15972倍。
隔离轨迹在production/capacity-diagnostic/trace.log，生产没有新增状态或诊断日志。
writer保留通用余量min(64KiB, 提示载荷/16, 剩余额度)，
避免小正文持有64KiB额外容量，没有新增BinarySize镜像、字段表或全量模型。
仅加余量的上一版多结果大组编码内存为1.07797倍，通过内存门槛；完整时间当时仍超限。
现改为合计所选且可用的连续载荷一次粗预留，并留4096B元数据估量；删除五处逐项提示，
记录Blocks/Ends保持。实际正文额度仍在写出回调判定，容量提示不维护精确字节布局。
该局部调整净增12行，无新增字段表、状态、物理检查或全局malloc策略。

两次测试公平性修正均保留全部原始资料：先消除raw逐part重分配，
再统一两侧连续数组回填实现。后一修正当时没有消除Full超限，
因此不能把剩余26.307ms差异归因为已经修复的测试实现不对称。
另外将逐元素判型改成每数组一次分派的诊断仍未改善Full：
20样本/5预热的raw/CBOR p95为6.175/32.221ms；它不是正式性能证据，
该无收益改动只封存在诊断目录，未并入现行工具。

后续分段诊断确认：逐项8MiB→16MiB扩容留下的旧8MiB缓冲虽已释放，仍占分配器arena，
并与完整循环的trim/重新触页交互。一次粗预留使相邻三种网格的局部Full中位改善，
当前正式百万网格场景也已通过。该归因不自动适用于Event；本轮Event尾部明显波动的原因尚未定位。
未因此更改门槛、挑选轮次或扩大生产实现。

历史指针均位于build/verification/cbor-phase1-20261105/：

- prototype-source/manifest.json：退役前原型源码及清单sha256，早期原型结果不作生产证据。
- production/other-before-equal-allocation/：raw重复扩容的不公平首轮Other。
- production/before-capacity-slack/：容量余量修复前完整样本，包含真实RSS超限。
- production/other-before-shared-numeric-fill/：回填实现统一前完整样本，包含Full超限。
- production/other-before-array-type-dispatch/：padding-only版本正式五轮的只读归档。
- production/array-type-diagnostic/：无收益数组级分派的源码、二进制和smoke，明确不作验收。
- invalid-float-tags/、invalid-record-selection/：错误标签/误选规模材料，不作验收证据。

## 完整复跑命令

在DCP根目录、已配置Release与Conan离线环境中执行。
缺少基线时准备脚本从Git提交归档，缺少隔离TinyCBOR包时通过Conan安装0.6.0静态/PIC。
不复制第三方实现、不恢复生产旧目标、不改共享build/release配置；
编译使用CPU1及以上、最多2个任务。

~~~bash
DCP_BUILD_JOBS=2 ./scripts/build.sh release
evidence=build/verification/cbor-phase1-20261105/production/recheck-$(date +%Y%m%d-%H%M%S)
python3 -B test/FastAcoustic/performance/cbor/prepare.py "$evidence"
python3 -B test/FastAcoustic/performance/cbor/prepare_other.py "$evidence"

# 等编译结束，记录实际背景；CPU0须位于当前可用亲和性中。
export DCP_CBOR_BACKGROUND="填写本轮实际CPU隔离和后台负载"
python3 -B test/FastAcoustic/performance/cbor/run_gate.py --evidence-dir "$evidence" --records 4096
python3 -B test/FastAcoustic/performance/cbor/run_gate.py --evidence-dir "$evidence" --records 131072
python3 -B test/FastAcoustic/performance/cbor/run_other.py --evidence-dir "$evidence/other" --cpu 0
python3 -B test/FastAcoustic/performance/cbor/test_tools.py
~~~

run_gate或run_other返回2表示性能未通过，不能用随后工具测试的0退出码覆盖该结论。
异常/缺失夹具等执行失败返回1。每次正式测量前检查冻结源码/静态库sha256。

仅复跑22个科学场景，不启动性能采样：

~~~bash
evidence=build/verification/cbor-phase1-20261105/production/coarse-reserve-final
for record_count in 0 31 4095 4096 4097 131072; do
  taskset -c 1 "$evidence/event-gate" cbor fixture "$record_count" 1 0 \
    "$evidence/fixture-$record_count" "$evidence/reference-$record_count.raw" \
    "$evidence/fixture-$record_count.cbor"
done
python3 -B test/FastAcoustic/performance/cbor/run_other.py --evidence-dir "$evidence/other" --science-only --cpu 1 \
  --case tl:15 --case tl:1048576 --case multiple:15 --case multiple:1048576 \
  --case rays:0 --case rays:31 --case rays:4095 --case rays:4096 --case rays:4097 --case rays:131072 \
  --case arrivals:0 --case arrivals:31 --case arrivals:4095 --case arrivals:4096 --case arrivals:4097 --case arrivals:131072
~~~

独立标准库的固定安装与六组Event核对：

~~~bash
evidence=build/verification/cbor-phase1-20261105/production/coarse-reserve-final
mkdir -p "$evidence/cross-language"
CBOR2_BUILD_C_EXTENSION=0 python3 -m pip install --no-binary=cbor2 --no-compile --no-cache-dir \
  --target "$evidence/cross-language/python" cbor2==5.6.5
npm install --prefix "$evidence/cross-language/node" --no-audit --no-fund --save-exact cbor-x@1.6.9
taskset -c 1 python3 -B test/FastAcoustic/performance/cbor/cross_language.py --evidence-dir "$evidence"
taskset -c 1 node test/FastAcoustic/performance/cbor/cross_language.mjs --evidence-dir "$evidence"
~~~

未覆盖：更大正文、大规模多频/多源、其他CPU/架构/编译器、Python/Node性能、真实海域物理精度。
这些未覆盖边界仍保留。以下诊断记载当时20ms规则下的9/10；当前按用户批准的60ms例外重判，见顶部结论。

## 后续诊断：完整路径差额

正式失败表保持不变。随后在隔离副本中拆分阶段并进行同一binary的分配器控制，
定位到默认Full组合生命周期反复收缩堆，导致下一轮编码与回填重新发生大量minor fault。
这解释了为何独立encode/decode增量不能直接相加得到Full差额，不能把26.307ms都归为CBOR解码慢。
诊断采用3轮、20预热、50样本，报告中位数；不替换正式p95，不修改生产分配器策略。
详见[本地隔离诊断报告](../../../../build/verification/cbor-phase1-20261105/production/full-gap-diagnostic/REPORT.md)
及同目录summary.json。一次粗预留已修复该目标场景；当时为9场通过、1场Event未过；现按用户批准例外接受，见顶部结论。


## 大Event的后续分段诊断

以下是批准例外前的隔离诊断，当时不更改9/10结论。3轮各50样本中位，编码Binary13.479ms、CBOR23.177ms，
解析0.004/0.779ms、回填15.184/15.325ms；稳定差额主要落在编码。列内计时得到CBOR列采集约6.914ms，
Text/Typed写出约15.908ms；插桩有扰动，且Binary也做字段提取，不能把这些绝对时间当作精确净增量拆分。
有界追加后CBOR Full累计750样本最大47.516ms，没有复现原80/85ms慢区段；原轮缺CPU/缺页数据，
长尾原因尚未定位。未调整生产分配器、协议、字段规则或性能门槛。
详见[Event分段报告](../../../../build/verification/cbor-phase1-20261105/production/event-full-diagnostic/REPORT.md)。


## 低成本优化候选的取舍

只做隔离候选，生产保持4096块。131072条Event的3轮50样本对照中，
缩为1024块编码中位省2.889ms，Full省1.638ms；512块编码省4.333ms，但Full增加0.250ms。
另一个保持4096分块的介质规则外提候选净增8行，编码省0.490ms，Full增加0.600ms。
以上均未合入；没有将局部p95较好或编码变快代替完整收益与正式失败状态。
详见[候选报告](../../../../build/verification/cbor-phase1-20261105/production/event-optimization-20261106/REPORT.md)。


## 按行与按列的隔离对照

比较标量行式与每行三组RFC8746 typed array的行式，字段名/类型每结果只写一次；
行/列均分别测现callback和同一直接buffer策略，并保留原Binary参照。原型仅Event，不进入生产目标。
131072条同buffer完整中位/p95为列45.455/50.096ms、typed行51.229/59.686ms、标量行104.194/119.802ms。
typed行编码可更快，但完整消费未获益；标准Python/Node路径也显示行式更多小对象、较大RSS。

不忽略反例：当前stream大组列p95仍95.577ms、typed行62.376ms，4096小组stream的typed行也较快。
因此结论是保留当前Event列式、暂不改协议，而非列式全面更快或长尾已修复；当时保留原规则9/10，现已另行批准性能例外。
本次3轮90样本主要对照、45样本wide及标准库3次观察，不作为新的正式门槛验收。
49组C++/16组跨语言逻辑一致、21对同格式writer字节一致，全部命令及局限见
[行列比较报告](../../../../build/verification/cbor-phase1-20261105/production/row-column-20261106/REPORT.md)。
