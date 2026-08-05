# DCP V1.2.1 纠正进度

| Phase | Status | Start HEAD | End HEAD | Debug | Release | Scope | Tree | Notes |
|---|---|---|---|---|---|---|---|---|
| C00 | ACCEPTED | 346fd6c914f7055a0e8629d2cae52a14971cf15b | c5d87b2935b62b62dcb045ae6f88a6531b4ef83f | 49/49 | 49/49 | PASS | PASS | checker 6/6；修复测试端口自碰撞；实现提交已固化 |
| C01 | ACCEPTED | c14651abae3c58e464af5abd0ce82cf242ce10f2 | 3e51daf | 49/49 | 49/49 | PASS | PASS | RAII Permit、Stop 终态收敛、异常归一化、失败原因贯通 |
| C02 | ACCEPTED | 8a894bd69c5004d7a1427f8dbbd19a3128b7a7f5 | 79440fab6272b4294a65d50333ddca0f1d308cb8 | 49/49 | 49/49 | PASS | PASS | Descriptor 路由、single-flight、异常收敛、Stop 终态、租约精确驱逐 |
| C03 | ACCEPTED | 36d463a66513b647c8a66f53d1157d65c5e02757 | 5abc5a088b3c9319f5e3dda11020d90037bb2830 | 49/49 | 49/49 | PASS | PASS | 回调构造期固定、endpoint 构造前确定、异常隔离；审查补充：flush 有限重试、硬上限 + 停机保留区、SessionPhase 状态机、在途容量模型、Draining 起算、旧响应不影响新修订 |
| C04 | ACCEPTED | e2b55f1f0e2ffa54de47e189fc5e341f6d04890e | d25909a870e170dac0dbfe6e6ed3bd77d862ae93 | 49/49 | 49/49 | PASS | PASS | Job 对账、状态映射、快照边界、类型收口与启停顺序完成；审查补充：执行端口异常收敛、Worker TTL 单一职责、结果 JSON 序列化错误处理及对账竞态测试；双轴审查 PASS |
| C05 | ACCEPTED | 20f5d98fa2510d61900091fa38dea2a40e7346d6 | 0500b75d905eec062232a193d87fe663509139ec | 49/49 | 49/49 | PASS | PASS | RuntimeDb 收敛为单向运维投影；完成 Worker/Plugin 事务投影、单调序列防乱序覆盖、ready 生命周期、运行库路径统一及写入失败降级；补充 RuntimeDb、WorkerService、Standalone 和安装场景测试 |
| C06 | ACCEPTED | c0064d92d6c3ad12d0c37e145b329a238fd7af1e | 265e4c675fb0acf4598e8e8e6b8e8509811f234b | 49/49 | 49/49 | PASS | PASS | App、Config、Main 与 Standalone 职责收口；完成共享 Plugin 进程配置、固定 endpoint、正式 RPC 单机链路、异常回滚、停止幂等及开发脚本统一；Scope 43/43、Tree 452/452、目标依赖检查通过 |
| C07 | ACCEPTED | 83adf9bee83084a7afc5186fb7b12e9b8e51d6cc | 59cfcc64e1414114857ce6d2c23c8b63811035fb | 49/49 | 49/49 | PASS | PASS | Schema v4、迁移链、可信状态、manual/systemd 编排、安装升级和卸载合同完成；V2 修复脚本与验收问题 |
| C08 | DOING | 99092ab3748507b1e0584af46e11ecf557ece484 | - | - | - | - | - | 以 `151a2bf` 为补丁基线执行 C08-01～04：Plugin 失效与 Runtime 有界性、生命周期与配置、构建测试工程、文档可维护性；等待本地构建测试验收 |
| C09 | TODO | - | - | - | - | - | - | 全量验收与发布 |
