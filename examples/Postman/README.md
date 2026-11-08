# 编译、安装与 HTTP 端到端测试

本目录提供 [DCP.postman_collection.json](DCP.postman_collection.json)，用于验收安装后从 HTTP 请求到完整声学结果返回的链路。
如需不配置任何变量、直接访问本机默认端口，请导入 [DCP.local.postman_collection.json](DCP.local.postman_collection.json)，URL 和完整 Body 均已填写。

以下示例对应当前 `VERSION` 的 **2.0.0 / Linux x86_64 / Release**，在 Linux 或 WSL Ubuntu 的 Bash 中执行。
Windows 的 Postman 可连接 WSL 内的服务；若 `127.0.0.1` 无法访问，先确认 Windows 到 WSL 的端口转发和防火墙配置。

自动测试的实际通过情况以本机命令输出为准；Postman 的正常计算必须在服务安装并启动后执行。

## 1. 编译

完整流程需要 Python 3.10+，并包含 tarfile 安全解包补丁（3.10 系列至少 3.10.12）。
构建工具还需要 CMake 3.16+、Ninja、GCC/G++ 13+、GNU make、Perl 5.10+ 和完整 C/C++ 开发工具链。
Conan 固定为 2.29.1，默认由仓库受控源码包离线恢复依赖；Linux x86_64 缺少匹配 Conan 时的 wheels 回退需要 `python3 -m pip`。
详见 [离线构建环境](../../.offline-env/README.md)。运行安装包不需要 Conan 或 CMake。

```bash
cd /home/ss/workspace/dcp
export DCP_REPO="$PWD"
DCP_BUILD_JOBS=4 bash scripts/build.sh release
```

主要程序生成在 `build/release/bin/`。`build.sh release` 登记测试，但默认不编译测试；下一步测试入口会增量构建所需目标。
首次恢复依赖需要从源码编译，耗时和内存用量取决于机器。需要详细构建输出时，在命令末尾添加 `--verbose`。

## 2. 先运行自动测试

**在人工安装和启动服务之前执行**。安装端到端测试会在临时目录安装正式发布包、启动看门狗和实际程序，随后发起 HTTP 声学请求。
测试要求本机默认端口 **8710 / 8720 / 8730** 空闲；已有服务占用时可在独立网络命名空间中运行，保持现有服务运行。
临时安装不会代替后面的人工安装。

```bash
cd "$DCP_REPO"

# 推荐：当前 Release 构建目录的全部 CTest
python3 scripts/run_tests.py release -- --parallel 1

# 如只需聚焦“打包 → 临时安装 → HTTP 请求 → 结果校验”，单独运行：
python3 scripts/run_tests.py release --suite scripts \
  --regex '^dcp_scripts_component_packages_test$' -- --parallel 1
```

两条命令按需要选择，无须在全量已通过后重复运行相同测试。`--parallel 1` 控制 CTest 并行执行数量；
测试入口增量编译目标时使用机器逻辑 CPU 数量。空测试选择会报错，不能视作通过。
安装测试会重新打包，并验证默认 combined、控制/执行分离和双执行节点等场景；它们仍是同机多进程测试。
真正的 systemd 服务测试需要独立的隔离环境，见 [部署说明](../../scripts/deploy/README.md)。

## 3. 打包并校验

```bash
cd "$DCP_REPO"
python3 scripts/build/package.py release

cd "$DCP_REPO/build/dist"
sha256sum -c dcp-2.0.0-linux-x86_64-release.tar.gz.sha256
tar -xzf dcp-2.0.0-linux-x86_64-release.tar.gz
cd dcp-2.0.0-linux-x86_64-release
```

SHA-256 命令必须在归档所在目录执行，校验成功应显示 `OK`。
发布物为 `build/dist/dcp-2.0.0-linux-x86_64-release.tar.gz` 及同名 `.sha256` 文件，解包目录同名。
如果目录已存在，先选择新的解包位置，避免把旧文件混入本次验收。
版本或目标架构变化时，以本次生成的实际包名替换以上文件名。

唯一全量包包含 Platform、Acoustic 和 Model，安装器依据包内清单组织运行文件。
开发示例仍在源码仓库，运行包不携带 `examples/FastAcoustic`。

## 4. 安装并确认就绪

### 推荐：普通用户测试安装

在刚才解包的目录执行，`--prefix` 指定安装父目录，实际安装根为其下的 `dcp/`。
安装器会立即启动看门狗、Platform 和默认声学实例，不需要再手动启动程序。

```bash
DCP_INSTALL_PARENT="$HOME/dcp-test"
DCP_INSTALL_ROOT="$DCP_INSTALL_PARENT/dcp"
bash install.sh --prefix "$DCP_INSTALL_PARENT" --service-manager manual

"$DCP_INSTALL_ROOT/bin/dcpctl" status all --format=json
"$DCP_INSTALL_ROOT/bin/dcpctl" role show
"$DCP_INSTALL_ROOT/bin/dcpctl" plugin list
```

预期角色为 `combined`，Platform 与 `acoustic` 的实际运行状态为就绪，HTTP 地址为 `http://127.0.0.1:8710`。
Model 组件已安装但默认待导入；没有实际模型和实例配置时不会启动空 Model 实例。
manual 模式不配置系统服务或开机启动。

### 可选：systemd 安装

仅在确实需要系统服务、且当前 Linux/WSL 已启用 systemd 时选择此方式；与上面的默认端口服务不能同时运行。
在解包目录中执行：

```bash
sudo bash install.sh --prefix /opt/dcp
sudo /opt/dcp/bin/dcpctl status all --format=json
sudo /opt/dcp/bin/dcpctl role show
sudo /opt/dcp/bin/dcpctl plugin list
```

首次默认安装会创建、开机启用并启动唯一 `dcp-watchdog.service`。
安装和升级规则见 [部署说明](../../scripts/deploy/README.md) 与 [发布包、安装与控制](../../docs/reference.md#7-发布包安装与控制)。

## 5. 导入 Postman 并发送请求

1. 在 Postman 导入本目录的 `DCP.postman_collection.json`。
2. 在集合变量中确认 `baseUrl=http://127.0.0.1:8710`、`acousticPluginId=dcp.acoustic`。
   `baseUrl` 不带末尾 `/`；访问远程服务器时改成该服务器可访问的 HTTP 地址和端口。
3. 将请求超时设为至少 `130000 ms`；计算较慢时可适当增大客户端超时。
4. 先执行 `01 正常链路`，确认就绪探针、目录、详情、指标和正常计算的断言通过。
5. 再执行 `02 错误边界`。此组刻意提交非法请求，预期响应包括 **400 / 405 / 415 / 404 / 406**；
   Runner 断言通过表示服务按合同拒绝请求，不代表这些请求计算成功。

声学请求为：

```http
POST {{baseUrl}}/api/dcp/v4/plugins/{{acousticPluginId}}/calculate
Content-Type: application/json
Accept: application/cbor
```

请求正文已内嵌 [Request.json](../FastAcoustic/Request.json) 的完整物理 JSON，无需上传文件，也不需要额外鉴权或业务请求头。
北向请求正文统一最多 4 MiB（4,194,304 字节），按实际编码后的字节数计算；分块上传同样累计检查，结果大小另有限制。
默认请求为 3 × 5 接收网格，不指定求解线程。可以在 Body 中修改物理输入；成功断言直接使用响应自带的实际 shape 解释数值。
请求快照用于复现和展示坐标标签，解码不依赖请求网格尺寸。修改必须保持物理输入与求解容量合法。
任务根据物理参数自动拆分工作块，由 max_running 决定的共享池执行；旧 NumThreads 兼容忽略，工作并行度只在服务端日志中记录。

**一次 POST 同步返回完整结果**，成功应为 HTTP `200`、`Content-Type: application/cbor`，
使用精确的 `Content-Length` 或标准 `Transfer-Encoding: chunked` 分帧；声学唯一输出为 `acoustic_cbor_v1`。
显式请求 `Accept: application/json` 或 `application/octet-stream` 返回 406；集合保留 JSON 输出406用例。
根对象包含 `format`、`runType` 和命名 `parts`，每类结果携带状态；连续数值使用 RFC 8746 typed arrays，
记录使用最多4096条的命名列块，分组累计终点保留原顺序。TL 为 float64，按深度主序排列。
`ResultParts` 显式选择附带结果；`ResultFormat` 已删除。

集合脚本通过 `pm.require('npm:cbor-x@1.6.9')` 使用固定版本标准 CBOR 库，检查 profile、状态、shape、标签、
列块和分组结构，再生成40×40有界TL预览；没有手写 CBOR 解析器。Postman 需支持 `pm.require` 并能够首次获取该标准包。
发送后点击响应区 **Visualize**，查看 TL（dB）数值表；默认3×5网格完整显示，大网格只预览前40行×前40列。
Raw 中的 CBOR 显示为乱码属正常现象，完整原始响应可保存为 `Result.cbor`；保存时保留响应原字节。
当前接口无需再轮询 Job 或调用结果下载接口。
响应脚本使用 Postman 的 [pm.response](https://learning.postman.com/docs/tests-and-scripts/write-scripts/postman-sandbox-reference/pm-response)
及 SDK [Response.stream](https://www.postmanlabs.com/postman-collection/Response.html) 读取原始字节，避免 UTF-8 转换改变浮点载荷。

本地脚本合同测试使用同一标准包模拟 `pm.require`，覆盖两个集合的主链路与短连接脚本、独立科学夹具、错误标签、
列块/分组和HTTP分帧；它不代表已经连接实际服务：

```bash
npm install --prefix build/test-dependencies/postman --no-save --package-lock=false cbor-x@1.6.9
NODE_PATH="$DCP_REPO/build/test-dependencies/postman/node_modules" \
  python3 -B test/FastAcoustic/system/test_postman_result_contract.py
```

默认没有实际 Model 模型包，因此本集合不提供虚构的可运行 Model 计算请求。
测试通过说明 HTTP 接入、实际执行与完整结果交付链路可用，以及上述错误边界符合合同；
它不能单独证明声学算法数值精度、跨机器网络、压力容量或所有模型的正确性。

### 出现一次成功、一次 socket hang up

旧安装的渐进读取连接状态会导致复用后的请求断连；需要重新编译并升级服务端。
新版集合正常链路省略 Connection，按 HTTP/1.1 默认复用；“03 连接模式”提供显式 `Connection: close` 的计算请求。
服务端默认空闲 5 秒关闭，客户端须在连接关闭后重新建连；这不限制计算时间。
`400/404/405/415` 错误边界用例是预期拒绝，与没有 HTTP 状态的 `socket hang up` 不同。
仅导入集合不会更新运行服务。旧程序尚未升级时，可临时为请求添加 `Connection: close`。

## 6. 用仓库 Python 客户端复核完整结果

如需自动校验并落盘，可在服务运行期间执行以下命令；它通过 HTTP 访问刚安装的程序，不链接构建目录的 DCP 库。
客户端要求 Python ≥3.8 与 `cbor2==5.6.5`，代码来自源码仓库，不要求运行包自带示例。

```bash
python3 -m pip install -r "$DCP_REPO/examples/FastAcoustic/requirements.txt"
python3 "$DCP_REPO/examples/FastAcoustic/HttpClientMain.py" \
  --endpoint http://127.0.0.1:8710 \
  --input "$DCP_REPO/examples/FastAcoustic/Request.json" \
  --output "$DCP_INSTALL_ROOT/Result.cbor" \
  --timeout-ms 130000
```

默认输入成功时输出一行 JSON，含 `NRz: 3`、`NRr: 5`、实际 `result_bytes` 及耗时，不含实际线程数，
并在完成 CBOR 结构与数值校验后保存原始响应。systemd 安装也可使用相同客户端和输出路径，只需保证输出目录存在且当前用户可写。

## 7. 测试结束后的启停

普通用户 manual 安装使用：

```bash
"$DCP_INSTALL_ROOT/bin/dcpctl" stop all
"$DCP_INSTALL_ROOT/bin/dcpctl" status all --format=json

# 下次继续使用：
"$DCP_INSTALL_ROOT/bin/dcpctl" start all
```

`stop all` / `start all` 改变本次实际运行状态，不改变插件实例的持久启用意图。
如果要停止 manual 看门狗本身及其受管进程，使用 `"$DCP_INSTALL_ROOT/bin/dcpctl" watchdog stop`。
systemd 安装对应使用 `sudo /opt/dcp/bin/dcpctl ...`。
