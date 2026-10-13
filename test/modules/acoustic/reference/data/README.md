# 原布局数据基线

此隔离目录只生成测试数据及预期清单，不进入生产目标。完整参考读源为
`Global/1/1_libs/ncCommon`，`Global/ncCommon` 当前修改只用于差异库存；完整驱动的模型和入口来源以
`../full` 的源清单为准。数据根通过 `DCP_ORIGINAL_DATA_ROOT` 映射原 `/root/resources/Data`。

夹具保存原变量名称、类型及维序：`elevation(lat,lon)` 为 `NC_SHORT`；
`sp_array(depth,lat,lon)` 为 `NC_DOUBLE`；`SVEL(DEPTH,LAT,LON)` 为 `NC_FLOAT`；
原 AcModelQuery 的三种材料读分支使用二维 `SSS/ALPHA/SD(LAT,LON)`、`NC_FLOAT`。
坐标均为 double。所有变量、维度、属性和完整原始数组在生成目录的 `expected/` 逐值保存；
float 数值先量化到 float32 再形成预期，不能把 generic CF 解包夹具用于本基线。

主网格纬度 20.4 至 21.2、经度 120.1 至 120.9，各 81 个坐标；声速深度为
0、10、25、50、100、200、400、700、1000 米。数值分别随深度、纬度、经度、月份或频档变化。
资源含全部 12 月 SSS、全球声速及原 14 档 ALPHA 和固定 SD，路径遵循旧 `SedimetData` 拼接。
原 `find_closest` 在相邻频率距离相同时选择较低档；材料读取 probe 的选定路径验证不能替代完整驱动的频率选档验收。
正常场景起点为 `(120.5,20.5)`，四方向查询 6km（对应原 CalRange=5km 的额外 1km）。
partial 区域网格纬度 20.8 至 20.999，起点纬度 20.98、查询 5km，正北部分点超过原
`ceil(maxLat)` 边界，要求所有方向、所有列重新从 `sp_1.nc` 读取。

缺测列由经度索引余数区别：常规、深度索引 2 的 -7、深度索引 2 的 -32000、顶部 NaN、
深度索引 3 的 NaN、深度索引 1 的 NaN。原 FIO 首负值或 NaN 截断；原全球仅 NaN 截断；
顶部缺测填 1500。当前 flat 源对两来源均使用非有限值或小于 -10000 截断，因此两种负值可区分来源变化。
缺测材料保留 NaN，由完整参考装配另验证其 1600/0.5/1.8 替代；读取器不会提前改默认值。
地形边界另含 20、-9、-10，验证原大于 -10 归零和取绝对值规则。

```bash
python3 test/modules/acoustic/reference/data/RunData.py \
  --evidence build/verification/unified-1012/s4-data-generation-new -- \
  --output build/verification/unified-1012/s4-reference/data-new \
  --global-dir /home/ss/workspace/Global \
  --netcdf-library /path/to/netcdf-c-4.9.2/lib/libnetcdf.so --real-data data
python3 test/modules/acoustic/reference/data/TestData.py \
  --evidence build/verification/unified-1012/s4-data-contracts-new
python3 test/modules/acoustic/reference/data/VerifyReader.py \
  --data-root build/verification/unified-1012/s4-reference/data \
  --probe /path/to/frozen-original-reader-probe \
  --output build/verification/unified-1012/s4-data-reader-new
```

生成器禁止写到 ignored `build/verification/unified-1012/s4-reference/data*` 之外；已有输出或日志拒绝覆盖。
`Manifest.json` 包含源摘要、路径映射、每文件身份和摘要、变量/维序、全值 C 回读数量及变化夹具。
`ReaderCases.json` 保存场景及两读源缺测预期。C 原始回读只证明格式和数据；`VerifyReader.py` 必须调用
冻结原接口，保存全部位置、距离、索引、轴、raw/processed 矩阵后逐值核对，不能据生成成功宣称采样验收。
材料调用原显式点数重载，借用原地形点数和已调整距离。原 Boost geographic 距离只由原驱动计算，
不以 Python 近似距离替换；当前观察到的调整距离在每次查询记录中冻结。

真实 `data/GEBCO_2026.nc` 与 `data/sp_1.nc` 只用 `NC_NOWRITE` 冻结完整元数据、坐标轴和三处矩阵样本，
不会复制巨大数据。`FreezeRealData.py` 另外以 1MiB 只读流取得全文件 SHA256 并复核前后 stat 身份。
`identity-change/sp_1.nc` 只改生成输出，验证同 inode、同 size 的数值变化明确报 `DatasetChanged`；
额外合同测试覆盖恢复 mtime、文件替换和未变化。该身份检查是隔离基线能力，原 metadata cache
只用 path/type/source 作 key，不能据此声称原读取或尚未实施的生产环境读取已具有变化失败合同。
