-- DCP 静态插件登记 Schema v12；Model 身份来自目录组合键。
-- 静态目录只维护稳定身份和包匹配名；模型版本来自实际包，不设版本准入。
PRAGMA foreign_keys = ON;
BEGIN IMMEDIATE;

CREATE TABLE plugin (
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

PRAGMA user_version = 12;
COMMIT;
