# P-1-01 代码与环境基线

> 冻结时间：2026-07-30
> 来源：实际 Git 命令与仓库实测，非归档名。

## Git 基线

| 项 | 值 | 命令 |
|---|---|---|
| 分支 | `2.1.1` | `git rev-parse --abbrev-ref HEAD` |
| HEAD commit | `a1972d662475882f8fa3884ac5e6c4ed5bd65c07` | `git rev-parse HEAD` |
| HEAD 描述 | 新增模型信息 | `git log -1 --format='%s'` |
| 工作区状态 | 干净，仅 2 个未跟踪新文档（v3.1、v2.1） | `git status --short` |
| src/ 源树哈希 | `e0da3779f8f3181d88ec13050beeae68ee8244f2` | `find src -type f \| sort \| sha1sum` |

工作区未跟踪文件（本对账引入，非历史代码改动）：

```text
docs/DCP完整架构设计方案_v3.1.md
docs/DCP架构整改实施方案_v2.1.md
```

## 版本与发布

| 项 | 值 |
|---|---|
| VERSION | `1.0.0` |
| Release notes | `docs/release-notes-2.1.1.md` |
| 当前活跃计划标记 | `.planning/.active_plan` = `master-refactor` |

## 工具链

| 项 | 值 |
|---|---|
| 编译器 | gcc (Ubuntu 15.2.0-16ubuntu1) 15.2.0 |
| CMake | 4.2.3 |
| Conan profiles | `aarch64`、`amd64` |
| aarch64 profile | `arch=armv8`、`compiler.cppstd=17`、`tools.cmake.cmaketoolchain:generator=Ninja` |

## 测试与构建现状

| 项 | 值 |
|---|---|
| 构建目录 | `build/debug` 存在 |
| 已构建测试二进制数 | 10 |
| test/ 一级结构 | `algorithm/ common/ fixtures/ master/ plugins/ scripts/ smoke/ standalone/` |

> 注：`test/` 下 cpp 文件嵌套较深（按模块/unit|integration|system 分层），10 个已构建二进制为上一次构建产物；P00 会重新固化测试总数与已知失败。

## 对账范围输入清单（P-1-02 用）

历史方案输入：

```text
.planning/*  （10 个子目录，见 historical-plans.md）
docs/Master模块重构执行方案.md
docs/DCPWorker模块重构整改方案.md
docs/DCP_Model插件与插件数据库整体整改可执行计划.md
docs/DCP_最新代码复核审查与整改报告_整改基线版.md
```

当前代码输入：

```text
src/   test/   CMakeLists.txt   resources/   scripts/   packaging/
```

## 基线约束

1. 后续所有对账结论以本基线的 `src/` 为准，不得引用旧 `progress.md` 的“已完成”标记替代代码证据。
2. 本基线冻结后，对账期间不得改动 `src/` 业务代码；只允许新增 `docs/refactor/` 产物。
3. `scheduler.proto`、`worker/Execution/`、`worker/Runtime/`、`worker/Service/` 等存疑项，由 P-1-05/P-1-06 逐一定性，不得在本阶段臆断。
