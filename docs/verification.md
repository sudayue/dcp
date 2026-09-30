# DCP 验证约定

验证范围由改动影响决定。构建与测试复用 `scripts/build.sh`、`scripts/run_tests.sh`；
`scripts/verify.sh` 统一格式和静态检查，并提供组合入口。所有命令在 Linux/WSL 中执行。

## 工具与规则来源

- C++17；CMake/Ninja/Conan 依赖流程沿用现有项目配置。
- 格式和静态分析固定使用 **LLVM 18**，优先选择 `clang-format-18` / `clang-tidy-18`。
  若仅有无版本后缀的命令，也必须是 18。可用 `CLANG_FORMAT`、`CLANG_TIDY` 指定同版本可执行文件。
- `.editorconfig` 统一 UTF-8、LF、文件末尾换行和缩进；
  `.clang-format` 定义 C++ 排版，`.clang-tidy` 定义正确性、命名和可读性检查。
- 配置语义参考 [clang-format 18 官方说明](https://releases.llvm.org/18.1.8/tools/clang/docs/ClangFormatStyleOptions.html)
  和 [clang-tidy 命名选项](https://releases.llvm.org/18.1.8/tools/clang/tools/extra/docs/clang-tidy/checks/readability/identifier-naming.html)。
  升级工具须同时评估配置、CI 和检查器测试，不能只替换本地默认命令。

格式顺序为对应头、标准库、第三方/系统头、项目头。
无路径第三方头（如 httplib.h、sqlite3.h）及 POSIX 头在配置中单独分类；
新增这类头时同步维护分类并验证，不把所有尖括号头都归入标准库。

## 命令与验证范围

```bash
# 只检查显式文件格式；不修改文件
./scripts/verify.sh format src/common/Net/Endpoint.cpp src/common/Net/Endpoint.h

# 静态分析：必须已有对应编译数据库和生成头
./scripts/build.sh debug
./scripts/verify.sh tidy --mode debug src/common/Net/Endpoint.cpp

# 日常改动：增量构建生产目标、编译并执行选定测试、检查指定文件
./scripts/verify.sh quick --suite common --regex endpoint -- \
  src/common/Net/Endpoint.cpp src/common/Net/Endpoint.h

# 纯脚本/配置修改可省略 C++ 文件列表
./scripts/verify.sh quick --suite scripts --regex verify

# 显式全量格式或静态分析
./scripts/verify.sh format --all
./scripts/verify.sh tidy --all --mode debug

# 合并/发布检查：全部格式、Debug/Release 构建测试、架构依赖检查、Debug tidy
./scripts/verify.sh full
```

无参数或非法参数返回失败，不启动全量验证。文件路径相对于调用目录。
`--all` 只选择 Git 跟踪的 `src/`、`test/`、`plugins/` 手写 C++；
新建未跟踪文件应显式列出。生成的 `.pb.h/.pb.cc`、build、Conan 缓存和外部源码不参与。

`tidy` 拒绝头文件作为独立输入，也拒绝不在编译数据库中的源文件，避免缺失参数时静默退化。
头文件变更须明确列出受影响编译单元；quick 只能防止“只给头文件”，无法自动证明调用者覆盖完整。
改变 CMake、编译选项或 Proto 后先构建，确保数据库与生成头为当前状态。
GCC 构建由检查入口读取 CMakeCache 中的实际编译器，显式选择其标准库路径；仅在静态分析中忽略
Clang 不识别的 GCC 告警选项（如 `-Wno-aligned-new`），实际构建仍保持 `-Werror`。
可选的 `DCP_ENABLE_CLANG_TIDY=ON` 使用相同版本和兼容参数，生成 Proto 目标不执行手写代码检查。
`--all` 遇到尚未配置的可选插件会明确失败，应先在构建中启用它，不跳过后声称全量通过。

quick 的多个 suite 取并集，regex 再取交集，测试选择规则完全沿用 run_tests.sh；
空匹配和失败退出会向上传递。quick 不做全部依赖隔离检查或 Sanitizer，不能代替 full。
full 首个失败即停止，之后的检查没有执行；它也不包含真实部署、性能验收和 Sanitizer。

## 按改动选择验证

| 改动 | 最小验证 | 何时扩大 |
|---|---|---|
| 文档、注释 | 内容/链接、`git diff --check`；C++ 注释另查格式 | 修改命令时实际验证入口 |
| C++ 实现 | 改动文件格式、受影响编译单元 tidy、构建和相关测试 | 行为变化补边界/失败回归 |
| 头文件、公开接口 | 上述检查与调用者编译/测试 | 跨模块接口增加消费者和集成测试 |
| RPC、路由、状态、容量、生命周期 | 对应单元与集成测试 | 执行链变化覆盖 HTTP/Standalone 系统测试 |
| CMake、依赖、Proto | 构建、相关测试、核心依赖隔离检查 | 合并/发布执行 Debug/Release 全量 |
| 验证脚本、格式/tidy 配置 | 脚本合同测试、真实工具配置/规则探针 | 验证 CI 使用相同工具和入口 |
| 内存、借用、并发 | 相关用例和有针对性的 Sanitizer | 不默认重跑全部配置 |

基础命令：

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug --suite master
./scripts/run_tests.sh debug --suite worker --regex task
./scripts/run_tests.sh debug --list --suite system
./scripts/run_tests.sh debug --suite scripts --regex verify
./scripts/run_tests.sh debug --xml

# 完整运行当前注册的测试，包含测试程序和夹具的增量编译
./scripts/run_tests.sh debug
./scripts/run_tests.sh release

# 依赖门禁需要已构建的核心测试，完整测试入口会构建它们
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
git diff --check
```

## 诊断处理与历史迁移

- 编译诊断、分析器和选定的高风险检查属于错误级，具体列表以 `WarningsAsErrors` 为准。
  命名、性能建议、认知复杂度和函数大小先作为提示，必须评估其含义，不能仅看退出码。
- 复杂度 45、语句数 100、参数数 5 是审查提示，不是强制拆分指标。
  不为消除诊断添加无意义包装、运行时断言或提高阈值。
- 确认误报时仅在最窄位置使用带检查名的 `NOLINT/NOLINTNEXTLINE` 并附中文理由；
  不在整个目录关闭规则。第三方接口命名和生成代码按其合同处理。
- 本次规则统一不授权全仓重排或业务重构。修改相关文件时逐步满足规则；
  全量检查发现的历史问题单独记录范围和数量，整改须另行安排。
- CI 保留全量格式检查，并固定与本地相同的版本和入口。
  历史格式问题仍会令门禁失败，不通过隐藏文件、扩大豁免或降低错误级掩盖。
- 交付报告写明实际命令、模式、测试范围、失败与未验证项。
  已有记录不能代替本次结果；未受后续改动影响的检查不重复执行。
