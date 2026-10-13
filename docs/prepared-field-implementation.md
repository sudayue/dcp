# Bellhop 已准备断面实施记录

本轮范围为 DCP 协议、固定受控原核和独立插件。Global 调用端后续接入。
提交依赖顺序为 Binary/BTL1、受控原核、运行时退出、插件公开操作、退役资产清理。

当前提交为第 3 阶段；阶段快照的实际构建与测试结果在提交前追加。

第 1 阶段已提交并验证：独立暂存快照使用现有 Conan Debug 工具链配置成功，构建协议、任务流、HTTP、投影和 BTL1 六个目标，CTest 6/6 通过（3.56 秒）；stage1-config/build/tests.log。

第 2 阶段已提交并验证：独立暂存快照配置并构建受控 Bellhop 原核、线程池测试及直调工具；CTest fastacoustic/thread_pool/prepare_fastaf_source 3/3 通过（4.37 秒），含固定源码校验、异常和捕获释放边界；stage2-config/build/tests.log。

本阶段暂存快照验证：独立暂存快照构建成功；执行服务、任务协调、宿主排空与 Runtime 定向复验 4/4 通过。额外 execution_instance 集成初轮失败；独立重复第1轮通过、第2轮再次在 app->Stop 超时失败，沿用已知停机竞态记录，未计为通过或扩大本轮修复范围；stage3-build/tests/core-recheck/instance-recheck.log。
