-- DCP Schema v12 预置插件目录；由 scripts/generate_plugin_catalog.py 生成。
-- 修改权威 JSON 后重新生成并提交；部署不读取 JSON。
-- 调用方负责事务；只补充稳定身份并更新展示名，不改变已有身份绑定。
CREATE TEMP TRIGGER dcp_catalog_identity_guard
BEFORE INSERT ON main.plugin
WHEN EXISTS (SELECT 1 FROM plugin WHERE plugin_id = NEW.plugin_id
    AND (adapter IS NOT NEW.adapter OR function_type IS NOT NEW.function_type
        OR model_id IS NOT NEW.model_id OR external_name IS NOT NEW.external_name))
BEGIN
    SELECT RAISE(ABORT, '权威目录与已有逻辑身份组合冲突');
END;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.1','am_bellhop_kylin_lib_IOA','model','propogation','1','am_bellhop_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.2','am_ram_kylin_lib_IOA','model','propogation','2','am_ram_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.3','am_oast_kylin_lib_IOA','model','propogation','3','am_oast_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.4','Bellhop_kylin_lib_SYSU','model','propogation','4','Bellhop_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.5','Ram_kylin_lib_SYSU','model','propogation','5','Ram_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.6','Kraken_kylin_lib_SYSU','model','propogation','6','Kraken_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.7','Bellhop_kylin_lib_ZAZN','model','propogation','7','Bellhop_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.8','Ram_kylin_lib_ZAZN','model','propogation','8','Ram_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.9','Kraken_kylin_lib_ZAZN','model','propogation','9','Kraken_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.10','Bellhop_kylin_lib_ZHC','model','propogation','10','Bellhop_kylin_lib_ZHC')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.11','Ram_kylin_lib_ZHC','model','propogation','11','Ram_kylin_lib_ZHC')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.12','Kraken_kylin_lib_ZHC','model','propogation','12','Kraken_kylin_lib_ZHC')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.13','Bellhop_kylin_lib_HEU','model','propogation','13','Bellhop_kylin_lib_HEU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.propogation.14','14','model','propogation','14','14')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

DROP TRIGGER dcp_catalog_identity_guard;
