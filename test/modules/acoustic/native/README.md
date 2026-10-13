# 原生环境与物理准备消费者

本目录保留 S4 原 `Global/1/1_libs/ncCommon` 的 15 组实际读取输出，并通过公开 `environment/Environment.h`
消费原生会话。`ExpectedCases.json` 只把旧证据中的文件路径转换为数据根相对路径；位置、索引、原矩阵、
处理后矩阵、首缺测索引和显式 NaN 字符串全部保留原值。来源、原 trace、梯度生成器及预期文件摘要见
`SourceManifest.json`，日常测试不依赖 Global 目录或旧 build 证据。
`ExpectedNegativeMaterialCases.json` 追加 S6 独立执行原 probe 获得的三材料负索引输出；原 15 组
预期及摘要保持不变。新变体只复制原 float 材料并将 LAT 轴减 2 度，使声速和地形仍有效而材料越界；
原 probe 使用地形同样的 7 点和实际 Geo 距离 6.560998273929628 km，全部位置和索引直接冻结。

`RunNativeComparison.py` 导入已冻结梯度工具的纯生成函数，生成全 202 个原布局 NC 文件；不调用需要
Global 源码身份的工具 main。每次运行创建独立目录，保留命令、真实退出码、完整消费者输出和报告。
可通过 `--data-root` 只读复用既有梯度数据。材料缺测资源以独立资源根符号链接映射到原正式文件名，
不修改既有夹具。正式选择为 18 个场景及 5 种检查器故障注入。

`NativeEnvironmentConsumer.cpp` 只链接公开环境目标、JSON 和 NetCDF C。它销毁 Reader 后移动 Session
并读取全部方向，按来源物理量找实际文件，再使用公开计划的有符号索引旁路读取原 NC 值。原值旁路仅
用于测试，不应用 CF 解包、缺测策略或物理默认；生产仍只保留一份已处理矩阵。

对照严格检查五来源完整性、实际声速布局、区域全断面回退、坐标轴、采样位置与索引、Geo 距离轴、
原物理标注轴、矩阵维序、首缺测索引和三种材料原 float 值。Geo 米轴为原 km 值乘 1000；物理轴保持
原 CalTL 的 `resolution * 60 * 1.852` 步长，再先乘索引、后乘 1000。浮点数不使用容差，NaN 只接受原
明确字符串；一格原值、一个位置、错误来源、null 替代数值和 null 替代材料 NaN 的注入必须被拒绝。
当前新资源的 fingerprint 独立验证，不与旧 inode/时间戳强行匹配。

`TypedEnvironmentPreparationTest.cpp` 验证正水深一次符号适配与负高程入口产生相同物理输入，并保留
原数组地址。陆地、浅水、错误负水深和缺测仍遵循既有准备失败规则；材料 NaN 保留既有合同失败，
默认替换、无传播填充值和衰减单位转换在 S7 验收。

正式入口：

```bash
./scripts/run_tests.sh debug --suite acoustic
```

专项直接运行：

```bash
python3 test/modules/acoustic/native/RunNativeComparison.py \
  --executable build/debug/test/modules/acoustic/native/dcp_acoustic_native_environment_consumer \
  --output build/verification/unified-1012/s6-native-comparison
```
