# DCP V1.2.1 纠正进度

| Phase | Status | Start HEAD | End HEAD | Debug | Release | Scope | Tree | Notes |
|---|---|---|---|---|---|---|---|---|
| C00 | ACCEPTED | 346fd6c914f7055a0e8629d2cae52a14971cf15b | c5d87b2935b62b62dcb045ae6f88a6531b4ef83f | 49/49 | 49/49 | PASS | PASS | checker 6/6；修复测试端口自碰撞；实现提交已固化 |
| C01 | ACCEPTED | c14651abae3c58e464af5abd0ce82cf242ce10f2 | 3e51daf | 49/49 | 49/49 | PASS | PASS | RAII Permit、Stop 终态收敛、异常归一化、失败原因贯通 |
| C02 | ACCEPTED | 8a894bd69c5004d7a1427f8dbbd19a3128b7a7f5 | 79440fab6272b4294a65d50333ddca0f1d308cb8 | 49/49 | 49/49 | PASS | PASS | Descriptor 路由、single-flight、异常收敛、Stop 终态、租约精确驱逐 |
| C03 | ACCEPTED | 36d463a66513b647c8a66f53d1157d65c5e02757 | 444d964e6ccf2bba67377cb6b1dbe47beeb844ad | 49/49 | 49/49 | PASS | PASS | 回调构造期固定、endpoint 构造前确定、异常隔离；三轮审查补充：flush 有限重试、事件队列硬上限 + 停机终态保留区（≥ maxTasks）、两阶段停机（PrepareStop/Stop）、Publish 准入可见、失败路径与并发压力覆盖 |
| C04 | TODO | - | - | - | - | - | - | Master 类型、Job 与调用链（用户要求暂停，C03 补充整改关闭后启动） |
| C05 | TODO | - | - | - | - | - | - | RuntimeDb 权威投影 |
| C06 | TODO | - | - | - | - | - | - | App、Config、Main 与 Standalone |
| C07 | TODO | - | - | - | - | - | - | Schema v4、dcpctl 与部署 |
| C08 | TODO | - | - | - | - | - | - | 文档、测试集合和工程收尾 |
| C09 | TODO | - | - | - | - | - | - | 全量验收与发布 |
