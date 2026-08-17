# DCP 离线构建环境

该目录用于在无网络的新对话容器中恢复 DCP 的 Python/Conan 源码构建环境。它不携带
Conan binary package 或构建中间产物，也不包含凭据、认证信息或远程仓库配置。

## 支持范围

- Linux x86_64
- CPython 3.10-3.14
- Conan 2.29.1
- CMake、Ninja、GCC/G++ 由运行容器提供
- 缓存包含完整 recipe/source，由远端当前 GCC 从源码构建
- 当前分发内容约 70 MiB，无需拆分即可低于 512 MiB 上传限制

## 使用

```bash
./.offline-env/bootstrap.sh

./scripts/build.sh debug
./scripts/run_tests.sh debug

./scripts/build.sh release
./scripts/run_tests.sh release
```

bootstrap 会：

1. 检查 Python、CMake、Ninja 和 GCC/G++；
2. 使用 `conan/` 离线安装到 `.offline-env/python-site`，不依赖系统 `python3-venv`；
3. 校验并用 Conan 原生格式恢复 `cache/sources/*.tgz`；
4. 检测当前编译器生成 Conan `default` profile；
5. 从项目源码重新导出 brpc recipe；
6. 禁用 ConanCenter，并导出 `DCP_OFFLINE=1`。

`scripts/build.sh` 会自动发现已恢复的环境，并设置 `CONAN_HOME` 与 `DCP_OFFLINE=1`。
也可以通过 `source .offline-env/bootstrap.sh` 在当前 shell 中载入变量。
如需临时使用其他 Conan home，可设置 `DCP_USE_OFFLINE_ENV=0`。

重复执行 bootstrap 是幂等的。需要强制重建运行时 cache 时：

```bash
DCP_OFFLINE_RESET=1 source .offline-env/bootstrap.sh
```

## 完整性校验

```bash
.offline-env/verify.sh
```

该命令会检查必需文件、SHA-256、禁止分发的 Conan 配置文件，并以根 `conanfile.py` 的
`requires + test_requires` 为权威清单，逐个确认 direct dependency 的 source 归档、
recipe 与 checksum 覆盖（不做固定数量判断）。

## 依赖闭包验收

```bash
.offline-env/verify-closure.sh
```

该命令先从受控 bundle 重建 fresh conan-home（不使用 `~/.conan2` 与历史缓存），
禁用全部 remote，再由 Conan 离线解析完整 host/build/test/transitive 依赖图，
并确认图中每个包都有对应 source 归档。这是离线闭包的最终权威验收；
完整可用性（源码编译）由 clean gate 的 Debug/Release 全量构建证明。

## 目录说明

- `bootstrap.sh`：离线环境入口。
- `verify.sh`：分发完整性与 direct dependency 静态入口校验。
- `verify-closure.sh`：fresh conan-home + `--no-remote` 完整依赖图闭包验收。
- `conan/`：Conan wheel 与 `python-deps/`，覆盖 CPython 3.10-3.14。
- `cache/recipes/`：可直接审查的 Conan recipe。
- `cache/sources/`：逐依赖 Conan 原生 recipe/source 归档，不含 binary。
- `profiles/linux-gcc*`：手工 Conan 命令可用的构建 profile。
- `bin/conan`：从项目内 Python 依赖目录启动 Conan。
- `python-site/`、`conan-home/`：bootstrap 生成的本地运行目录，不随源码分发。

## 安全边界

分发包不得包含以下文件：

- `credentials.json`
- `auth.json`
- `remotes.json`
- 远程仓库 Token、用户名或密码

更新任何分发资产后必须重新生成根目录 `SHA256SUMS`，并再次运行 `verify.sh`。整个 `.offline-env`
应保持小于 512 MiB。
