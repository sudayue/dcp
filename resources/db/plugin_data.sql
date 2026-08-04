-- DCP 插件权威数据库 Schema v4 基线数据
-- Model 身份来源于 config/PROPOGATION.json 中已审核的 id 1..13；id=14 为测试占桩，不导入。
-- 版本号去除 V/v 前缀；plugin_id 为外部兼容合同，必须显式分配并在迁移中原值保留。
-- function_type/theory/institution/operating_system 属模型包元数据，不再复制到权威身份库。

BEGIN IMMEDIATE;

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (1, 'model', 'am_bellhop_kylin_lib_IOA', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (2, 'model', 'am_ram_kylin_lib_IOA', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (3, 'model', 'am_oast_kylin_lib_IOA', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (4, 'model', 'Bellhop_kylin_lib_SYSU', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (5, 'model', 'Ram_kylin_lib_SYSU', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (6, 'model', 'Kraken_kylin_lib_SYSU', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (7, 'model', 'Bellhop_kylin_lib_ZAZN', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (8, 'model', 'Ram_kylin_lib_ZAZN', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (9, 'model', 'Kraken_kylin_lib_ZAZN', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (10, 'model', 'Bellhop_kylin_lib_ZHC', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (11, 'model', 'Ram_kylin_lib_ZHC', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (12, 'model', 'Kraken_kylin_lib_ZHC', '1.5', 1);

INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (13, 'model', 'Bellhop_kylin_lib_HEU', '1.5', 1);

-- 源码构建 Demo Host：dcp_plugin_host 解析为 host/1001。
INSERT INTO plugin (plugin_id, plugin_type, name, package_version, enabled)
VALUES (1001, 'host', 'demo_model', '1.0', 1);

COMMIT;
