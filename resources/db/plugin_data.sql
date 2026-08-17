-- DCP 插件权威数据库 Schema v5 基线数据
-- Model 身份来源于 config/PROPOGATION.json 中已审核的 id 1..13；id=14 为测试占桩，不导入。
-- 版本号去除 V/v 前缀；当前基线数据 subtype 为空，复合身份（非空 subtype / 跨 type/subtype 复用 id）已由 Schema 与解析链路支持。
-- function_type/theory/institution/operating_system 属模型包元数据，不再复制到权威身份库。

BEGIN IMMEDIATE;

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 1, 'am_bellhop_kylin_lib_IOA', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 2, 'am_ram_kylin_lib_IOA', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 3, 'am_oast_kylin_lib_IOA', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 4, 'Bellhop_kylin_lib_SYSU', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 5, 'Ram_kylin_lib_SYSU', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 6, 'Kraken_kylin_lib_SYSU', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 7, 'Bellhop_kylin_lib_ZAZN', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 8, 'Ram_kylin_lib_ZAZN', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 9, 'Kraken_kylin_lib_ZAZN', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 10, 'Bellhop_kylin_lib_ZHC', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 11, 'Ram_kylin_lib_ZHC', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 12, 'Kraken_kylin_lib_ZHC', '1.5', 1);

INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('model', '', 13, 'Bellhop_kylin_lib_HEU', '1.5', 1);

-- 源码构建 Demo Host：dcp_plugin_host 解析为 host/1001。
INSERT INTO plugin (type, subtype, id, name, package_version, enabled)
VALUES ('host', '', 1001, 'demo_model', '1.0', 1);

COMMIT;
