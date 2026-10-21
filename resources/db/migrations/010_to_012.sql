-- 静态身份 Schema 10 -> 12：稳定外部名称归 plugin，历史发布版本只保留在迁移备份中。
-- 此路径不经过 Schema 11 的双版本相等限制；同身份的匹配名仍必须唯一。
PRAGMA foreign_keys = ON;
BEGIN IMMEDIATE;

CREATE TEMP TABLE dcp_v12_migration_guard (
    valid INTEGER NOT NULL CHECK (valid = 1)
);
INSERT INTO dcp_v12_migration_guard
SELECT NOT EXISTS (
    SELECT p.plugin_id FROM plugin p LEFT JOIN plugin_release r USING(plugin_id)
    WHERE p.adapter = 'model'
    GROUP BY p.plugin_id
    HAVING count(r.version) = 0 OR count(r.external_name) != count(r.version)
        OR count(DISTINCT r.external_name) != 1
) AND NOT EXISTS (
    SELECT 1 FROM plugin p JOIN plugin_release r USING(plugin_id)
    WHERE p.adapter != 'model' AND (r.external_name IS NOT NULL OR r.external_version IS NOT NULL)
);

CREATE TABLE plugin_next (
    plugin_id TEXT NOT NULL PRIMARY KEY
        CHECK (length(plugin_id) BETWEEN 1 AND 128
            AND substr(plugin_id, 1, 1) GLOB '[a-z]'
            AND plugin_id NOT GLOB '*[^a-z0-9._-]*' AND instr(plugin_id, char(0)) = 0),
    display_name TEXT NOT NULL DEFAULT ''
        CHECK (typeof(display_name) = 'text' AND length(CAST(display_name AS BLOB)) <= 512),
    adapter TEXT NOT NULL
        CHECK (adapter = '' OR (length(adapter) BETWEEN 1 AND 128
            AND substr(adapter, 1, 1) GLOB '[a-z]' AND adapter NOT GLOB '*[^a-z0-9._-]*'
            AND instr(adapter, char(0)) = 0)),
    function_type TEXT,
    model_id TEXT,
    external_name TEXT
        CHECK (external_name IS NULL OR (typeof(external_name) = 'text'
            AND length(CAST(external_name AS BLOB)) BETWEEN 1 AND 512
            AND external_name = trim(external_name) AND instr(external_name, char(0)) = 0
            AND external_name NOT GLOB ('*[' || char(1) || '-' || char(31) || char(127) || ']*'))),
    UNIQUE(function_type, model_id),
    CHECK ((adapter = 'model' AND function_type IS NOT NULL AND model_id IS NOT NULL AND external_name IS NOT NULL
            AND length(function_type) BETWEEN 1 AND 128
            AND substr(function_type, 1, 1) GLOB '[a-z]'
            AND function_type NOT GLOB '*[^a-z0-9._-]*'
            AND length(model_id) BETWEEN 1 AND 128 AND substr(model_id, 1, 1) GLOB '[1-9]'
            AND model_id NOT GLOB '*[^0-9]*'
            AND plugin_id = 'model.' || function_type || '.' || model_id)
        OR (adapter != 'model' AND function_type IS NULL AND model_id IS NULL AND external_name IS NULL))
);

INSERT INTO plugin_next
SELECT p.plugin_id,p.display_name,p.adapter,p.function_type,p.model_id,r.external_name
FROM plugin p LEFT JOIN (
    SELECT plugin_id,external_name FROM plugin_release GROUP BY plugin_id,external_name
) r USING(plugin_id);
DROP TABLE plugin_release;
DROP TABLE plugin;
ALTER TABLE plugin_next RENAME TO plugin;
DROP TABLE dcp_v12_migration_guard;
PRAGMA user_version = 12;
COMMIT;
