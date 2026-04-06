# cmake — CMake 模块与依赖

- **[DcpThirdParty.cmake](DcpThirdParty.cmake)**：配置 third_party 目录路径，设置 CMAKE_PREFIX_PATH 等。
- **[DcpDependencies.cmake](DcpDependencies.cmake)**：集中 `find_package`、对外 `dcp::` 别名、`dcp_external_includes` 等。
- **`Find*.cmake`**：如 `Findbrpc.cmake`，供 `find_package` 使用。

新增第三方/系统库时，请优先在本目录与 [docs/adding-dependencies.md](../docs/adding-dependencies.md) 描述的流程中扩展，避免在各子目录重复 `find_package`。
