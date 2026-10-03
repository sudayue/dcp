# 独立原实现重放

本目录保存用于测量的冻结提取模板，生产目标不编译或链接它们。
模板中原标识符/格式保留取证原貌；CMake 模板在独立输出目录生成实际测量项目。
SourceManifest.json 固定 Global HEAD、54 个源/头摘要和提取模板摘要。
旧七组提取摘要仍留在 ReferenceManifest.json；扩展 g/b 夹具使用原公共 setter。

~~~bash
python3 test/acoustic/reference/ReplayOriginal.py --global-dir /path/to/Global --output build/verification/original-reference-new
~~~

输出目录必须尚不存在；脚本不修改原 Global 或 canonical 夹具。
要求 C++17 工具链、CMake、Ninja、Threads 和 Boost 头；构建 -O2 -DNDEBUG，NumThreads=1。
18 个 TL 输入各运行三次；测量/未插桩函数和固定结果逐值比较，另核对六个采样与 21 个观测值。
实际命令、编译器、摘要和重复结果写 report.json，失败保留日志并退出非零。

本工具不运行 TaskClient、原底质查询或温盐转声速，不能替代这些部署流程的验收。
1D PCHIP 原对照不具备重复性，不包含在通过夹具中；公开 SDK 2D 环境采用原 Quad。
