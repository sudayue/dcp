# fastaf外部上游候选

resources/fastaf是外部模型copy。本轮不修改其内部算法、对象布局、数学API或格式导出；以下12项只保留原问题证据和改法建议，交由外部维护者判断。本轮尝试实现及专属测试已全部撤回，不声称问题已修复。

| 编号/原优先级 | 原问题证据 | 上游建议 |
|---|---|---|
| PG04 / P2 | `input_Sz_Rz_RR.hpp:37–44`仅NRr>2设Delta_r；`influence.cpp:901–905/220–221`Cerveny小轴除零转整数，正式调用仍返回成功 | 真实Rr坐标定位支持单点/双点/非均匀轴，补齐Cerveny首积分线段贡献，稀疏轴与近源独立物理参考回归通过 |
| PG05 / P2 | `bhc_params.h:1024–1069`Field_output.create先改新拥有模式再clear旧Data，浅→深误free、深→浅漏；非法尺寸污染状态 | 删除无正式消费者的Field_output及浅深复制get输出旧API，现行calculate使用独占结果 |
| PG06 / P2 | `input_boundary.hpp:379–405`get_ATI/BTY分配N−2却写N−1 | 删除无正式消费者且数组越界的旧ATI/BTY getter，实际边界计算保留 |
| PG07 / P2 | `bhc_interface.cpp:301–317/353–359`多次裸new构造失败不析构旧拥有；`bhc_params.h:745–774`RayInfo第二分配失败泄漏 | 参数/输出/工作缓存RAII；RayInfo禁止复制，构造10个分配点失败均无泄漏 |
| PG08 / P3 | `resources/fastaf/include/ray_region_analyzer.h:69–92`与`src/convergence/ray_region_analyzer.cpp:18–41/244–265`私有RayPoint同21字段逐项复制 | 移除重复21字段公开RayPoint映射，收敛为唯一实际声线分析表示，保留真实CSV/收敛分析行为 |
| PG09 / P3 | 原核paramsBase/outputBase空虚钩子，bhc_interface按值具体类型内部无替换需求 | 删除无真实替换需求的paramsBase/outputBase、空析构/Preprocess钩子和未读参数，当前具体值/调用者直接维护真实不变量 |
| PG10 / P3 | `bhc_params.h:875/917/920/932`等无消费参数；AnalyzerOptions无效配置、RaySummary仅搬运值，台账逐项定位 | 删除内核死字段/配置和重复RaySummary状态，不删除实际数学变量 |
| PG11 / P2 | parameters.AttenUnit默认0(F)，ssp.AttenUnit默认5(W)；setter:167–169才同步、Default:239只写ssp | 衰减单位由单一入口决定，默认W与水体/半空间显式W一致，非零吸声回归通过 |
| PG13 / P3 | 原核ApplyContribution22参、InfluenceGeoCore21参、RayUpdate19参等，完整清单和逐参数台账见plugins.md | 50组旧宽API按真实职责收口；RayTrace维护积分状态、RayInfluence维护同声线贡献、ReceiverEigenSearch维护接收搜索，double贡献与float输出边界分离，无新转发层/参数袋 |
| PG14 / P2 | `json_in_out.cpp:102–106`源深写Rz、`:219–225`C2D写alphaR、`:573–585`底形写ATI却发布空BTY | 删除无正式消费者的错误旧JSON导出，正式结果路径保留 |
| PG15 / P2 | `bhc_interface.cpp:2406–2422`10字符plottype却write80字节，读出存储边界 | 删除无正式消费者的危险SHD导出，消除80字节越界读路径 |
| PG17 / P2 | 数学职责重构的逐字段复核发现BuildReverbEvent原先无条件读取global halfspace，long边界实际材料来自准确segment，grain分支又可读取未建立的halfspace字段；vacuum/rigid本无材料却仍被读取。32组合哨值回归使错误来源可被识别，不以默认初始化掩盖。 | 边界事件材料按halfspace/grain与准确segment/global来源选择，vacuum/rigid不读取无意义材料；不靠默认初始化掩盖读错来源 |

上述行号属于原审查快照；不作为当前函数行号。DCP只保留既有FastAcousticLocal适配入口和必要的宿主、传输、测试变更。
