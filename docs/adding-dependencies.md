# 新增第三方库依赖

本文说明在 DCP 中**新增**第三方库依赖时的推荐流程。DCP 依赖管理统一由 Conan 2 负责。

## 1. 原则

1. **优先 ConanCenter**：能用 ConanCenter 现成 recipe 的，直接在 `conanfile.py` 的 `requires` 中声明版本。
2. **自建 recipe**：ConanCenter 没有或不满足要求时，在 `conan/recipes/<name>/all/` 下编写自建 recipe（参考 `conan/recipes/brpc/`）。
3. **版本固定**：在 `conanfile.py` 中固定版本号，避免 `latest` 等浮动引用。
4. **架构支持**：Conan profile（`conan/profiles/amd64`、`conan/profiles/aarch64`）控制目标架构，依赖需支持双架构编译。

## 2. 接入步骤

### 2.1 声明依赖

在 [`conanfile.py`](../conanfile.py) 的 `requires` 中添加：

```python
requires = (
    "brpc/1.17.0",
    "protobuf/3.21.12",
    ...
    "<name>/<version>",   # 新增依赖
)
```

如需调整选项（如 `shared`、`nothreads` 等），在 `default_options` 中以 `"<name>/*:<option>": <value>"` 形式声明。

### 2.2 CMake 解析

[`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) 通过 Conan 的 `CMakeDeps` 生成器调用 `find_package(CONFIG)` 解析依赖。新增依赖需在此处添加：

```cmake
find_package(<name> CONFIG REQUIRED)
```

如该依赖需供多个模块以统一别名引用，添加 `dcp::` 别名（CMake ≥3.11 可别名 IMPORTED target）：

```cmake
add_library(dcp::<alias_name> ALIAS <name>::<target>)
```

Conan 导入目标会传播自己的头文件路径；不要再创建聚合所有第三方头路径的 INTERFACE 目标。
由直接使用该依赖的最窄业务目标声明链接关系，并按公开接口是否暴露该依赖选择 `PRIVATE` 或 `PUBLIC`：

```cmake
target_link_libraries(<owning_target> PRIVATE dcp::<alias_name>)
# owning_target 的公开头包含该依赖头时改用 PUBLIC
```

### 2.3 使用依赖

在具体 `CMakeLists.txt` 里执行：

```cmake
target_link_libraries(<target> PRIVATE|PUBLIC dcp::<alias_name>)
# 或直接用 Conan 生成的目标名
target_link_libraries(<target> PRIVATE <name>::<target>)
```

### 2.4 自建 recipe（仅 ConanCenter 不满足时）

参考 `conan/recipes/brpc/all/`：包含 `conanfile.py`（recipe）与 `conandata.yml`（源码 URL/sha256）。在 `conan/recipes/<name>/config.yml` 中声明可用版本。构建前需 `conan export conan/recipes/<name>/all --version=<version>` 注册到本地 cache（`scripts/build.sh` 的 Conan 流程会自动处理 brpc，新增 recipe 需在 `scripts/build.sh` 与 `docker/Dockerfile.build-base` 中补一行 `conan export`）。

## 3. 离线 / Docker 构建

- **本地离线**：`scripts/build/prepare_source_cache.sh` 打包全量 Conan cache，目标机 `scripts/build.sh --cache-restore <file>` 恢复后构建。
- **Docker**：`docker/Dockerfile.build-base` 固化 Conan 依赖编译层（首次联网构建一次），`docker/Dockerfile.standalone` 从该镜像出发仅编译 DCP 源码。新增依赖只需重建 build-base 镜像。

## 4. 参考文件

| 文件 | 作用 |
|------|------|
| [`conanfile.py`](../conanfile.py) | Conan 2 依赖声明（requires / options） |
| [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) | `find_package(CONFIG)` 解析依赖、`dcp::` 别名、RPATH |
| [`conan/recipes/brpc/all/`](../conan/recipes/brpc/all/) | 自建 Conan recipe 示例 |
| [`conan/profiles/amd64`](../conan/profiles/amd64) / [`conan/profiles/aarch64`](../conan/profiles/aarch64) | Conan 架构 profile |
