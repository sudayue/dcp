-- DCP 插件权威数据库基线数据（对应整改方案 §5.2）
-- 来源：外部 config/PROPOGATION.json 的 models 中 id 1-13 共 13 条正式模型。
-- 外部 id=14 为测试占桩（name 为字符串 "14"），不导入。
-- 版本号统一去除前导 V/v（如 V1.5 -> 1.5）；plugin_id 使用已审核的显式基线值。
-- 不导入 freqs / datas / bathy_depths（不参与 plugin_id 分配）。

BEGIN IMMEDIATE;

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (1, 'model', 'am_bellhop_kylin_lib_IOA', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (1, 'PROPOGATION', 'RAYS', '中国科学院声学所', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (2, 'model', 'am_ram_kylin_lib_IOA', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (2, 'PROPOGATION', 'PARABOLIC_EQUATION', '中国科学院声学所', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (3, 'model', 'am_oast_kylin_lib_IOA', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (3, 'PROPOGATION', 'WAVENUMBER_INTEGRATION', '中国科学院声学所', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (4, 'model', 'Bellhop_kylin_lib_SYSU', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (4, 'PROPOGATION', 'RAYS', '中山大学', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (5, 'model', 'Ram_kylin_lib_SYSU', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (5, 'PROPOGATION', 'PARABOLIC_EQUATION', '中山大学', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (6, 'model', 'Kraken_kylin_lib_SYSU', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (6, 'PROPOGATION', 'NORMAL_MODES', '中山大学', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (7, 'model', 'Bellhop_kylin_lib_ZAZN', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (7, 'PROPOGATION', 'RAYS', '中安', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (8, 'model', 'Ram_kylin_lib_ZAZN', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (8, 'PROPOGATION', 'PARABOLIC_EQUATION', '中安', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (9, 'model', 'Kraken_kylin_lib_ZAZN', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (9, 'PROPOGATION', 'NORMAL_MODES', '中安', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (10, 'model', 'Bellhop_kylin_lib_ZHC', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (10, 'PROPOGATION', 'RAYS', '中海潮', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (11, 'model', 'Ram_kylin_lib_ZHC', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (11, 'PROPOGATION', 'PARABOLIC_EQUATION', '中海潮', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (12, 'model', 'Kraken_kylin_lib_ZHC', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (12, 'PROPOGATION', 'NORMAL_MODES', '中海潮', 'KYLIN_10_SP1');

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (13, 'model', 'Bellhop_kylin_lib_HEU', '1.5', 1);
INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
VALUES (13, 'PROPOGATION', 'RAYS', '哈工程', 'KYLIN_10_SP1');

-- 源码构建 Demo Host：由 dcp_plugin_host 查询该权威身份并注册为 host/1001。
INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (1001, 'host', 'demo_model', '1.0', 1);

COMMIT;
