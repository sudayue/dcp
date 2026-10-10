# infra — 基础技术工具

仅维护 config、log、identity、net 四类与 DCP 执行机制无关的窄能力。infra/json 已删除，JSON 校验由实际业务消费者维护。
本模块不包含执行协议、任务通信、数据发布或租约，不依赖 contracts、Platform、插件框架或领域实现。

YamlReader 的 Get/GetOr/Fill 共用类型转换与错误约定；缺失或 null 由可选读取保留调用方默认值，类型不符仍失败。
配置文件路径、业务默认值、网络目的地和实例生命周期由所属进程装配提供。

公共业务值与线上合同归 contracts；共同数据运行能力归 data；共同执行通信归 transport。
