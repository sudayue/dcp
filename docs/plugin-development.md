# 独立插件开发

DCP 维护公共框架和 SDK；每个具体插件由独立仓库维护。当前两个本地仓库位于 DCP 同级，
分别为 dcp-plugin-acoustic 和 dcp-plugin-model；DCP 的 plugins/acoustic、plugins/model 是其 submodule 检出。

## DCP 源码集成

~~~bash
git -c protocol.file.allow=always submodule update --init plugins/acoustic plugins/model
DCP_OFFLINE=1 ./scripts/build.sh release --plugins acoustic,model
~~~

本地文件协议只在该命令生效，不修改全局 Git 配置。普通核心构建不初始化插件，也不自动访问网络。
可用 `--plugins model` 或 `--plugins acoustic` 选择单个插件。显式选中但未初始化时立即报错。
CMake 对应参数是 `-DDCP_PLUGINS='acoustic;model'`；`DCP_BUILD_PLATFORM=OFF` 可关闭 Platform。

各仓库保留独立历史和版本。通过 `git -C plugins/acoustic switch -c <分支>` 在 submodule 中开发，
先在插件仓库提交，再更新主仓库 gitlink。独立仓库和 submodule 检出是两份工作树，修改不会自动同步。
接入正式托管后使用 `git submodule set-url plugins/acoustic <URL>` 和 `git submodule sync` 更新来源；
本次未设置远端、未推送。主仓库历史不因插件提取而改写。

## 构建和安装 SDK

~~~bash
DCP_OFFLINE=1 ./scripts/build.sh release --sdk-only
cmake --install build/release --prefix /tmp/dcp-plugin-sdk --component plugin_sdk
~~~

SDK 安装公共作者接口、宿主入口、JSON/快照等可选支持及静态链接所需实现库。
CMake package 为 DcpPluginSdk，目标沿用现有名称：dcp::plugin_api、dcp::plugin_application、
dcp::plugin_json_input、dcp::plugin_input_snapshot、dcp::plugin_log，以及编译告警目标。
无需额外包装类。内部库出现在链接闭包中不表示其内部头文件属于作者 API。

SDK 版本跟随 DCP VERSION。第三方依赖仍由 Conan 提供，使用与 SDK 构建时相同的编译器、
libstdc++11 ABI、profile 和依赖锁定基线。SDK 不重复打包第三方开发环境，不新增 SDK Conan 配方。
当前离线环境的 profile 为 `.offline-env/conan-home-v2/profiles/dcp-offline`，
锁文件为同目录的 `dcp-offline.lock`；使用该缓存时设置对应 CONAN_HOME。

## 插件仓库独立构建

插件仓库包含自己的 conanfile.py、VERSION、CMakeLists.txt 和独立测试。
先用相同 Conan profile/lock 准备插件依赖，再通过 CMAKE_PREFIX_PATH 指向 SDK：

~~~bash
python3 /tmp/dcp-plugin-sdk/share/dcp/sdk/prepare.py --plugin . --output build/release -- -s build_type=Release \
    -pr:h=<SDK的host-profile> -pr:b=<SDK的build-profile> \
    --lockfile=<SDK依赖锁文件> --lockfile-partial --build=missing
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=build/release/conan_toolchain.cmake \
    -DCMAKE_PREFIX_PATH=/tmp/dcp-plugin-sdk
cmake --build build/release --parallel 4
ctest --test-dir build/release --output-on-failure
~~~

联合构建直接复用 DCP 已有目标；独立构建通过 find_package 获取安装后的同一组目标：

~~~cmake
find_package(DcpPluginSdk 2.0.0 EXACT CONFIG REQUIRED COMPONENTS author_api_v4)
add_executable(dcp_plugin_example src/ExampleMain.cpp src/ExamplePlugin.cpp)
target_link_libraries(dcp_plugin_example PRIVATE dcp::plugin_application dcp::warnings)
~~~

源代码实现 Plugin，并从 RunPluginMain 的业务回调调用 RunPluginProcess。资源初始化、执行、取消和真实排空合同保持。
入口通过 PluginConfig 加载一次配置快照，再调用 ReadPluginLaunchOptions 交给 SDK 读取端点、实例名和日志选择，
随后把插件自己的并发、算法线程及期限策略交给 PluginLaunchOptions。PluginDataDirectory 提供实例数据根；
静态身份通过 SDK 默认目录查询，实例描述可补充插件实际读取的业务文件。
实际需要 JSON 输入、快照或身份解析时再链接对应目标。
插件源码无需包含 Platform 实现或复制公共 Proto，不新增运行时注册框架。

算法、包解析及 ABI 测试随插件维护；框架内部白盒和跨 Platform 场景通过 DCP 联合构建运行。
声学系统测试的 DCP 公共资源通过 DCP_SOURCE_DIR 显式提供，声学自有数据从插件仓库读取。
独立科学 reader 不依赖执行宿主。

## 新插件与交付边界

新插件建立自己的 Git 仓库，提供 VERSION、CMakeLists.txt、conanfile.py 及 cmake/Modules.cmake，
按现有模块职责格式登记自己的 src 文件；以 plugins/<名称>/src/ 为联合构建文件归属路径。
DCP 增加一个 submodule 后即可通过 DCP_PLUGINS 显式选择。依赖由所选插件 recipe 合并，
测试自行提供 test/CMakeLists.txt；联合测试可使用现有 dcp_add_gtest/dcp_add_script_test 助手。

逻辑身份、操作及编码遵循现有合同，运行后向 execution/combined 登记。Model 包继续使用
model_info.json + lib/，无需为了新增模型复制宿主。现有静态身份规则不变。

本次保留 acoustic/model/platform 全量包及部署机制；生成全量包必须显式构建两个正式插件。
新插件的产品安装支持需作为后续明确任务接入，不把目录存在自动解释为生产安装授权。


## SDK 维护边界

DCP 的固定入口是 `sdk/`：`CMakeLists.txt` 维护安装导出，`cmake/` 维护包配置，
`conan/dependencies.py` 是框架与安装 SDK 的公共依赖版本/链接选项/ABI 唯一来源，
`prepare.py` 合并插件额外依赖并调用 Conan。插件 `conanfile.py` 只声明自己的
`PluginConan.requires` 与 `default_options`，不复制 brpc/protobuf 等公共版本。

通用宿主的候选作者头为 `sdk/include/dcp/plugin/Abi.h`。旧可执行插件使用兼容 SDK，
由 `sdk/legacy/include/dcp/plugin/` 安装 Types、Plugin、Process、Workflow 和 Input 五个头。
C++ 实现仍在各所属模块，构建会拒绝超出五个公开头的安装清单。
SDK 安装导出以 DCP_PLUGIN_SDK_AUTHOR_TARGETS 为作者目标清单；dcp::_sdk_* 供宿主解析静态链接闭包。
author_api_v4 标识当前 C++ 作者接口。独立构建需要从包含该组件的 DCP 源码将 SDK 安装到干净前缀。

算法库独立编译。计算适配包含 `<dcp/plugin/Plugin.h>`，通过请求、结果和上下文执行计算。
有子调用的适配层显式包含 `<dcp/plugin/Workflow.h>`，通过 `context.ForPlugin(...).Call(...)` 发起。
程序入口使用 `<dcp/plugin/Process.h>`，由 `RunPluginMain` 处理通用 CLI 和受管进程，
再用 `RunPluginProcess(options, creator, &command)` 启动宿主。
业务自有的 inspect/verify、配置和身份规则留在插件。不得包含 HostApp、Shutdown、
内部子调用端口、准入租约或实例代次配置；输入解析后可以 `ReleaseInput()` 提前释放信用。
可选 JSON 输入和快照使用 `<dcp/plugin/Input.h>`。日志按需链接 `dcp::plugin_log`，
SDK 在允许记录时才调用消息生成函数，并将结果交给宿主后端。

SDK 只提供与自身构建平台/工具链/ABI/依赖选项一致的二进制消费合同；
独立仓库仍应固定匹配的 SDK 版本和 Conan profile/lock。
