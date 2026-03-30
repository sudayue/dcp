# bin — 构建与测试脚本

| 脚本 | 作用 |
|------|------|
| [build.sh](build.sh) | `cmake` 配置（Ninja）+ `cmake --build`；参数 `debug` / `release` / `clean` |
| [package.sh](package.sh) | 打发布用 `tar.gz` 到 `dist/` |
| [run_tests.sh](run_tests.sh) | 封装 `ctest` 与按 suite 过滤 |

完整容器内使用顺序见 [docs/container-workflow.md](../docs/container-workflow.md)；测试说明见 [test/README.md](../test/README.md)。
