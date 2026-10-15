# DCP 测试说明

## 1. 运行入口

```bash
# 全量
./scripts/run_tests.py debug
./scripts/run_tests.py release

# 按模块
./scripts/run_tests.py debug --suite contracts
./scripts/run_tests.py debug --suite platform
./scripts/run_tests.py debug --suite platform
./scripts/run_tests.py debug --suite plugin_framework
./scripts/run_tests.py debug --suite platform --regex combined
./scripts/run_tests.py debug --suite scripts

# 按层级
./scripts/run_tests.py debug --suite unit
./scripts/run_tests.py debug --suite integration
./scripts/run_tests.py debug --suite system

# 列表、正则和 XML
./scripts/run_tests.py debug --list --suite integration
./scripts/run_tests.py debug --suite platform --regex plugin
./scripts/run_tests.py debug --suite plugin_framework --xml
```

多个 `--suite` 取并集，`--regex` 与 suite 结果取交集。测试集合以 CTest 标签为权威，不维护独立测试名清单。

## 2. 目录约定

```text
test/<module>/unit/
test/<module>/integration/
test/<module>/system/
test/scripts/
```

C++ 测试目标使用 `dcp_<module>_<name>_test` 命名，并由公共 CMake helper 自动标记 module/layer。脚本测试通过 `dcp_add_script_test` 显式标记。

## 3. 重点覆盖

- Common：协议、状态、描述符、YAML、Endpoint
- Master：配置、Worker 路由、Job、RuntimeDb、HTTP 与 HA
- Worker：MasterSession、Task、Plugin 目录、注册、客户端和 App 生命周期
- Plugin：身份解析、执行器、PluginRuntime、进程配置、Host App 和注册会话
- Standalone：配置与正式 RPC 组合链
- Scripts：数据库生成、dcpctl、启停、打包安装和测试集合合同

## 4. 新增测试要求

- 优先通过公开接口、RPC、App 或 CLI seam 验证行为；
- 覆盖边界、异常、并发和回滚，不测试私有实现细节；
- 涉及端口的测试必须使用项目端口工具，避免同进程自碰撞；
- 新增测试必须具有唯一 module/layer 标签，并能被 `run_tests.py --list` 发现。
