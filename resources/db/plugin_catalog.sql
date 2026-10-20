-- DCP Schema v10 预置插件目录；由 scripts/generate_plugin_catalog.py 生成。
-- 修改权威 JSON 后重新生成并提交；部署不读取 JSON。
-- 调用方负责事务；只更新展示名、补充缺失发布，不覆盖已登记发布。
CREATE TEMP TRIGGER dcp_catalog_identity_guard
BEFORE INSERT ON main.plugin
WHEN EXISTS (SELECT 1 FROM plugin WHERE plugin_id = NEW.plugin_id
    AND (adapter IS NOT NEW.adapter OR function_type IS NOT NEW.function_type
        OR model_id IS NOT NEW.model_id))
BEGIN
    SELECT RAISE(ABORT, '权威目录与已有逻辑身份组合冲突');
END;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.1','am_bellhop_kylin_lib_IOA','model','propogation','1')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.1','1.5','am_bellhop_kylin_lib_IOA','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.2','am_ram_kylin_lib_IOA','model','propogation','2')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.2','1.5','am_ram_kylin_lib_IOA','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.3','am_oast_kylin_lib_IOA','model','propogation','3')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.3','1.5','am_oast_kylin_lib_IOA','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.4','Bellhop_kylin_lib_SYSU','model','propogation','4')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.4','1.5','Bellhop_kylin_lib_SYSU','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.5','Ram_kylin_lib_SYSU','model','propogation','5')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.5','1.5','Ram_kylin_lib_SYSU','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.6','Kraken_kylin_lib_SYSU','model','propogation','6')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.6','1.5','Kraken_kylin_lib_SYSU','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.7','Bellhop_kylin_lib_ZAZN','model','propogation','7')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.7','1.5','Bellhop_kylin_lib_ZAZN','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.8','Ram_kylin_lib_ZAZN','model','propogation','8')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.8','1.5','Ram_kylin_lib_ZAZN','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.9','Kraken_kylin_lib_ZAZN','model','propogation','9')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.9','1.5','Kraken_kylin_lib_ZAZN','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.10','Bellhop_kylin_lib_ZHC','model','propogation','10')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.10','1.5','Bellhop_kylin_lib_ZHC','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.11','Ram_kylin_lib_ZHC','model','propogation','11')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.11','1.5','Ram_kylin_lib_ZHC','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.12','Kraken_kylin_lib_ZHC','model','propogation','12')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.12','1.5','Kraken_kylin_lib_ZHC','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.13','Bellhop_kylin_lib_HEU','model','propogation','13')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.13','1.5','Bellhop_kylin_lib_HEU','1.5');

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)
VALUES('model.propogation.14','14','model','propogation','14')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;
INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)
VALUES('model.propogation.14','1.5','14','1.5');

DROP TRIGGER dcp_catalog_identity_guard;
