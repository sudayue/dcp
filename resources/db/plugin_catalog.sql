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

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.1','FlowNoise_kylin_lib_IOA','model','noise','1','FlowNoise_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.2','WindNoiseBellhop_kylin_lib_SYSU','model','noise','2','WindNoiseBellhop_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.3','TotalNoise_kylin_lib_ZHC','model','noise','3','TotalNoise_kylin_lib_ZHC')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.4','TotalNoise_kylin_lib_SYSU_check','model','noise','4','TotalNoise_kylin_lib_SYSU_check')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.5','RainNoiseBellhop_kylin_lib_SYSU','model','noise','5','RainNoiseBellhop_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.6','TotalNoiseKraken_kylin_lib_SYSU','model','noise','6','TotalNoiseKraken_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.7','am_nlempw_kylin_lib_IOA','model','noise','7','am_nlempw_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.8','am_nlempu_kylin_lib_IOA','model','noise','8','am_nlempu_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.9','TotalNoise_kylin_lib_SYSU','model','noise','9','TotalNoise_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.10','TotalNoiseBellhop_kylin_lib_SYSU','model','noise','10','TotalNoiseBellhop_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.11','TotalNoiseRam_kylin_lib_SYSU','model','noise','11','TotalNoiseRam_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.12','TotalNoise_kylin_lib_ZAZN','model','noise','12','TotalNoise_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.noise.13','ShipNoiseBellhop_kylin_lib_SYSU','model','noise','13','ShipNoiseBellhop_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.1','SurfaceReverbRay_kylin_lib_SYSU','model','reverberation','1','SurfaceReverbRay_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.2','VolumeReverbNormal_kylin_lib_SYSU','model','reverberation','2','VolumeReverbNormal_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.3','VolumeReverb_kylin_lib_ZAZN','model','reverberation','3','VolumeReverb_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.4','BottomReverb_kylin_lib_ZAZN','model','reverberation','4','BottomReverb_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.5','TotalReverb_kylin_lib_ZAZN_check','model','reverberation','5','TotalReverb_kylin_lib_ZAZN_check')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.6','TotalReverb_kylin_lib_ZAZN','model','reverberation','6','TotalReverb_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.7','am_reverb_p_linux_lib','model','reverberation','7','am_reverb_p_linux_lib')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.8','BottomReverbRay_kylin_lib_SYSU','model','reverberation','8','BottomReverbRay_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.9','am_reverb_p_sm_kylin_lib_IOA','model','reverberation','9','am_reverb_p_sm_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.10','am_reverb_e_kylin_lib_IOA','model','reverberation','10','am_reverb_e_kylin_lib_IOA')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.11','SurfaceReverbExp_kylin_lib_SYSU','model','reverberation','11','SurfaceReverbExp_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.12','VolumeReverbExp_kylin_lib_SYSU','model','reverberation','12','VolumeReverbExp_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.13','BottomReverbExp_kylin_lib_SYSU','model','reverberation','13','BottomReverbExp_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.14','SurfaceReverb_kylin_lib_ZAZN','model','reverberation','14','SurfaceReverb_kylin_lib_ZAZN')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name)
VALUES('model.reverberation.15','BottomReverbNormal_kylin_lib_SYSU','model','reverberation','15','BottomReverbNormal_kylin_lib_SYSU')
ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;

DROP TRIGGER dcp_catalog_identity_guard;
