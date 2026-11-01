# DCP 离线构建环境

本目录托管当前 DCP 依赖的完整 Conan recipe/source 归档。将这些改动提交后，只复制完整
`.git/` 并在空目录执行 `git reset --hard HEAD` 即可还原源码和离线资产；无需另带 Conan 缓存、
Global 工程或外部下载文件。普通 Git 文件必须包含归档正文，不能依赖 Git LFS 的外部对象。

## 构建前置条件

- Linux 原生 x86_64 或 aarch64；其他系统和交叉编译不属于本离线入口的验收范围。
- Python 3.10+、CMake 3.16+、Ninja、GNU make、GCC/G++ 13+。
- 完整 C/C++ 开发环境：binutils、libc 和 libstdc++ 的开发头文件、链接库。
- Bash、util-linux 的 flock、常用 GNU 工具（coreutils、findutils、grep、sed、awk、tar、gzip）。
- Perl 5.10+ 及核心模块；OpenSSL 的配置及生成脚本需要它，DCP 程序运行不需要 Perl。
- Conan 精确版本以 `conan/CONAN_VERSION` 为准，当前为 2.29.1。

源码包不包含预编译库，所有依赖由目标机器自己的工具链编译。工具名存在不等于任意版本和系统均兼容；
实际验收环境、执行命令和未覆盖范围记录在 `docs/verification.md`。

DCP 自有目标使用严格 C++20；Conan 依赖默认继续使用 C++17，只有共享 Abseil 头定义的
Abseil/protobuf/brpc 链统一使用严格 C++20。外部 Model 算法包和 FastAcoustic 原核继续使用 C++17。
依赖版本不因语言标准变化而升级；Model 的 `cstr/string_ref` 和 libstdc++11 ABI 合同保持。

已安装可正常运行的 Conan 2.29.1 时不需要 pip。没有匹配系统 Conan 时，现有 wheels 可在
Linux x86_64 / CPython 3.10–3.14 下离线安装到项目运行目录，此回退路径需要 `python3 -m pip`。
aarch64 应预装匹配版本的 Conan；本目录不提供 aarch64 Python wheels。

## 使用

```bash
# 自动检测工具、校验、恢复源码缓存，并离线构建。
./scripts/build.sh release
./scripts/build.sh debug
./scripts/run_tests.py debug

# 可单独恢复；source 同时将环境变量交付当前 shell。
source .offline-env/bootstrap.sh

# 首次源码编译可按机器内存降低并行数。
DCP_BUILD_JOBS=4 ./scripts/build.sh release
```

构建入口优先使用系统 Conan，自动恢复受控源码包到项目内独立的运行缓存，登记现行 brpc/Eigen
本地 recipe，检测当前编译器，并将系统 CMake 的真实版本声明为 Conan 的平台工具。
全部 remote 被禁用，安装使用 `--no-remote`；运行时从清单生成锁文件，固定 host/build/test
依赖的 recipe revision。重复执行恢复保持幂等，源码缓存被清理后从入库归档重新恢复，
失败不将部分缓存标为完成。本地 brpc/Eigen recipe 的实际导出 revision 必须与分发清单一致；
修改本地规则后需要先刷新分发，入口会明确拒绝旧规则与旧锁的混用。

原有 `conan-home/` 不会被新入口清理。缓存位置由 bootstrap 导出，生成文件不随源码分发。
需要使用自己的 Conan 环境并绕过仓库离线自举时设置 `DCP_USE_OFFLINE_ENV=0`；
`--cache-restore` 仍用于调用者明确选择的外部 Conan 缓存归档。

## 校验与验收

```bash
.offline-env/verify.sh
.offline-env/verify-closure.sh
```

`verify.sh` 检查清单、SHA-256 完整覆盖、实际源码、recipe revision、原生 Conan metadata，
并拒绝 binary package、缺失归档及根声明中遗漏的固定依赖。
`verify-closure.sh` 在全新缓存中用 Conan 解析 Debug/Release 的 host/build/test/transitive 图，
逐项比较受控清单中的精确 recipe revision，不使用用户历史缓存。

`--no-remote` 约束 Conan 仓库访问，不能证明第三方 recipe 的所有阶段均无外部下载。
完整验收还必须在真正断网、无历史缓存的新环境中恢复并实际编译。

## 分发内容与维护

- `cache/Manifest.json`：当前完整依赖闭包的精确 recipe 引用和对应归档。
- `cache/sources/*.tgz`：由 Conan 原生 `cache save <name/version#revision>` 生成的
  recipe、export_sources、完整 source 归档；不带 `:*`，不打包 binary。
- `cache/recipes/`：便于审查的 recipe、conandata 和补丁，保留已有有效内容。
- `conan/`：可选的 Conan/Python wheel 回退安装包。
- `bootstrap.sh`、`bin/conan`、`runtime.py`：工具选择、缓存恢复和平台 profile。
- `verify.sh`、`verify.py`、`verify-closure.sh`：静态完整性和实际依赖图验收。
- `SHA256SUMS`：全部受控分发文件的校验和。

依赖版本以根 `conanfile.py` 为权威；recipe revision、源码和补丁必须匹配。
更新时保留未变依赖，补齐缺失源码，更新清单、恢复规则和 `SHA256SUMS`，
然后执行静态、全新闭包和断网实际构建验收。Conan 原生归档不得手工修改。

已在联网环境完整准备当前依赖源码后，可增量刷新受控分发：

```bash
python3 scripts/build/dependencies.py offline-bundle --conan-home /path/to/prepared-conan-home
```

该工具不联网或编译，先检查完整图的源码，再由 Conan 原生打包；仅复用校验和和 revision
均匹配的归档。缺源码、生成或静态校验失败时不发布部分分发。已退出图的旧归档只按旧清单
定向移除，用户文件及未登记资产保留。

`conan-home*`、`python-site*`、`venv/` 是运行目录，不入库。
用户原有 `cache/` 顶层普通 `.tar.gz` 不属于受控清单，也不会被 bootstrap 当作 Conan 归档恢复。
分发内容保持小于 512 MiB；不包含 credentials.json、auth.json、remotes.json 等本机配置。

缓存恢复与使用期通过 canonical Conan home 外的 `<home>.dcp-lease` 协调。自举准备/替换持排他租约，
成功后将同一文件描述符降为共享租约，`source` 的 shell 及其官方构建会话退出时自动释放。
测试、静态分析、打包和外部声学 runner 从构建元数据取得同一 home，并在完整使用期持共享租约；
已有构建可从真实 Conan toolchain 路径恢复该关联。多个消费者可以并行，RESET 等待全部使用者退出。
活跃会话内的子进程不得 RESET 自身缓存，应先结束该会话。直接调用底层 CMake/Ninja 的使用者应执行
`python3 scripts/build/cache_lease.py --run build/debug -- <命令>` 取得相同使用期租约。
