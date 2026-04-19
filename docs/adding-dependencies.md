# 新增系统库 / 第三方库依赖

本文说明在 DCP 中**新增**动态库或头文件依赖时的推荐流程。

## 1. 原则

1. **优先使用 third_party 目录**：将预编译库放置在 `third_party/libs/<arch>/` 下，头文件放置在 `third_party/include/` 下。
2. **版本控制**：固定库版本，在 `third_party/README.md` 中记录版本信息。
3. **架构支持**：同时支持 x86_64 和 aarch64 架构。

## 2. CMake 接入

DCP 使用 `find_library` + `find_path` + `IMPORTED` 目标模式管理依赖，不使用 `find_package`。
所有依赖查找和目标创建集中在 [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) 中。

### 新增依赖步骤

1. **放置文件**：将预编译 `.so` 放到 `third_party/libs/<arch>/<dep_name>/`，头文件放到 `third_party/include/`。
2. **在 `cmake/DcpDependencies.cmake` 中添加查找逻辑**：
   - 在 `_dcp_tp_subdirs` 列表中添加 `<dep_name>`（用于自动添加 CMAKE_PREFIX_PATH 和 RPATH）。
   - 添加 `find_library` 查找 `.so` 文件，添加 `find_path` 查找头文件目录（如果需要）。
3. **创建 IMPORTED 目标**：在 `cmake/DcpDependencies.cmake` 的 "创建导入目标" 区域添加：
   ```cmake
   if(NOT TARGET <dep_name>)
       add_library(<dep_name> SHARED IMPORTED GLOBAL)
       set_target_properties(<dep_name> PROPERTIES
           IMPORTED_LOCATION "${<DEP>_LIBRARY}"
           INTERFACE_INCLUDE_DIRECTORIES "${<DEP>_INCLUDE_DIR}"
       )
   endif()
   ```
4. **创建 dcp:: 别名**：在 "dcp:: 别名目标" 区域添加 `add_library(dcp::<name> ALIAS <dep_name>)`。
5. **使用依赖**：在具体 `CMakeLists.txt` 里执行 `target_link_libraries(... PRIVATE|PUBLIC dcp::<name>)`。

### dcp_external_includes

仅当多个模块需要**同一组 SYSTEM 头路径**时，向 `dcp_external_includes` INTERFACE 目标追加 `target_include_directories`。

## 3. 参考文件

| 文件 | 作用 |
|------|------|
| [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) | 集中路径探测、`find_library`/`find_path`、IMPORTED 目标与 `dcp::` 别名 |
| [`cmake/Findbrpc.cmake`](../cmake/Findbrpc.cmake) | 自定义 Find 模块示例 |
| [`third_party/README.md`](../third_party/README.md) | 依赖版本说明 |
