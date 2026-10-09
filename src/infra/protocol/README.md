# protocol — 通用协议与通信

Common/Node/Plugin 保存跨进程 v4 协议；声学业务 Proto 位于 modules/acoustic/protocol。
两处使用 cmake/DcpProto.cmake 的同一规则，各协议只注册和生成一次，生成目标仍独立按需链接。
协议字段、包名、版本、生成头名称与安装合同保持不变。

ExecutionV4Codec 转换公共合同与线协议；接收边界校验远程输入，发送边界只编码已确认的完整结果。
无法编码时向 RPC Controller 报告传输失败，不补齐业务结果或改写已经提交的成功。
TaskInvocationRpcSupport 在构造时绑定本进程身份、输入限额和具名业务端口，单次方法只接收标准 RPC 参数。
authorizeExecution 同步复核元数据及实际输入长度，成功时保留业务服务缩短的期限；
validateCaller 仅用于本机派发前复核父作用域，控制端由 invokeChild 内的 TaskCoordinator 校验。
必需端口缺失时构造失败。异步子回复独立保留请求关联和一次完成权，借用 controller/response 至 done 返回，
不借用原请求或适配对象；业务授权仍由 TaskCoordinator/NodeExecutionService 决定。

ExecutionControlClient 只查询/取消 Node 或 Plugin 的实际执行；TaskInvocationClient 面向本机任务入口或控制端，
统一处理子调用、执行确认、退出报告及子取消。所有真实请求和尾部均计入同一通信账本，包括零字节与同步短 RPC。
CloseInvocations 停止新业务并取消在途调用，保留退出控制通道；最终报告结束后 Close 全部通信并 WaitDrained。
完成、取消或通信结束均不能推断远端业务已退出。

通信能力不负责调度、登记恢复、容量选择或业务终态，只依赖公共合同与技术窄目标。
