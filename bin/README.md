# bin — 构建与测试脚本

| 脚本 | 作用 |
|------|------|
| [build.sh](build.sh) | `cmake` 配置（Ninja）+ `cmake --build`；参数 `debug` / `release` / `clean` |
| [package.sh](package.sh) | 委托到 `scripts/package.sh distributed`，向后兼容入口 |
| [run_tests.sh](run_tests.sh) | 封装 `ctest` 与按 suite 过滤 |

完整启停、安装卸载脚本见 [scripts/](../scripts/)；测试说明见 [test/README.md](../test/README.md)。
