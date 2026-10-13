# 原 SCJS 文件与任务解析参考

本目录是隔离执行适配，不被生产或正式测试 CMake 引入。canonical 来源为用户补齐的
`Global/1` 完整快照。直接编译其原 `ScjsResIO.cpp`，使用原 `InterFace.h/CalEntity.h`，
三个 `JsonPro.cpp` 函数在构建时逐字提取；不重建任务解析器、不修改 Global。
`SourceManifest.json` 固定 22 个来源摘要。current 新入口与旧快照的 6 项差异单列于
`RequestMapping.json`，83 项参数/分支规则均带 source、line、unit，另有30种模式的源码矩阵。
参数与文件执行结果和只读取证规则分别标记，源码矩阵不等于完整科学参考通过。

独立构建复用工作区已有的 nlohmann/json 头和系统 Boost 头。只构建本项目，不进入
原 Global CMake，因此没有原 POST_BUILD 的部署动作；编译并行最多 2。

```bash
cmake -S test/modules/acoustic/reference/files \
  -B build/verification/unified-1012/s4-files-build -G Ninja \
  -DGLOBAL_DIR=/home/ss/workspace/Global \
  -DREFERENCE_JSON_INCLUDE=/path/to/cached/nlohmann/include \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/verification/unified-1012/s4-files-build --parallel 2
python3 test/modules/acoustic/reference/files/VerifyFiles.py \
  --executable build/verification/unified-1012/s4-files-build/scjs_reference_files \
  --output build/verification/unified-1012/s4-files-run-new
```

输出目录必须不存在，旧证据不覆盖。验证包含 5 个原写→原读工况（BIN/TXT、同主干
冲突前缀、0层）、9 个截断/错头负向、1个BIN优先用例和11个原JsonPro参数用例。
BIN与原机器序的
完整预期字节比较；TXT 保留默认流精度和行末逗号。冲突工况前缀为
`<parent(resultPrefix)>/cases/<caseIndex>/<basename(resultPrefix)>`，返回顺序与 caseIndex一致。
这些人工矩阵验证文件合同，不宣称它们是原 Main 的科学结果。

`--read` 清单格式为 `scjs-files-manifest/v1`，`cases` 是有序数组，每项包含：

```json
{
  "caseIndex": 0,
  "resultPrefix": "/tmp/result_",
  "allDepthBase": "/tmp/result_ResAllDepth_<旧后缀>",
  "minValBase": "/tmp/result_ResTLMinVal_<旧后缀>",
  "directionCount": 2,
  "rangeCount": 51,
  "layers": [{"depthIndex": 0, "depthM": 0, "basePath": "/tmp/result_ResTLAllDep_<旧后缀>_0"}]
}
```

使用 `readResAllDepth`、两种 `readResTLMinVal`、`readResTLAllDepLayer` 和
`readResTLAllDepOneValue`。JSON 输出 `scjs-files/v1` 保留每个原函数返回值、全部矩阵值、
逐格结果及完整清单状态，供 S9 的独立 SDK 导出消费者比较。正常退出0；完整清单失败2；
工具/参数/解析异常退出1。参考消费者自己的1000万格保护仅限制诊断工具内存，
不构成生产物理上限。

原读取接口的限制必须保留：BIN整层能拒绝截断，但前半单格仍可能成功；TXT缺行仍
可能返回成功。消费者同时检查层数/阈值数量/完整逐格结果，以完整清单判定交付，
不将新增 Safe 读取接口冒充原消费者，也不将单格成功当作完整文件成功。

完整 driver 的真实文件可以只读消费：

```bash
python3 test/modules/acoustic/reference/files/ConsumeDriverFiles.py \
  --executable build/verification/unified-1012/s4-files-build/scjs_reference_files \
  --task-dir build/verification/unified-1012/s4-original-run/single-bin \
  --direction-count 2 --range-count 51 \
  --output build/verification/unified-1012/s4-files-single-bin
```

方向与距离数量取完整 driver 的实际输入；此脚本只扫描原命名及固定10m层后缀，
所有正文交给原 C++ 读取函数，保存消费命令、真实退出码、非空选择、文件长度与摘要。
原文件不携带坐标轴，消费结果不能代替物理轴和科学数值验收。当前执行平台外的
机器字节序和 aarch64 尚未覆盖。

最终完整原 Main 已覆盖 single/active × BIN/TXT 四个组合，每组39个文件、37层、
7548格均由原整层与逐格接口一致消费。BIN与TXT同工况按原6有效位逐值严格一致，
最大格式舍入误差分别为0.000470dB与0.000478dB。最终证据为
`build/verification/unified-1012/s4-files-delivery-final.json`。未计算、无传播、观测和
阵列等83条规则/30模式的source-only部分仍须在后续阶段实际验收。
