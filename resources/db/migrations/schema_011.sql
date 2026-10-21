-- 固定静态身份 Schema 11；保留六列身份和两列静态发布，供历史迁移验收。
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

CREATE TABLE plugin_release (
    plugin_id TEXT NOT NULL REFERENCES plugin(plugin_id) ON DELETE CASCADE,
    version TEXT NOT NULL
        CHECK (length(version) BETWEEN 1 AND 128 AND version NOT GLOB '*[^!-~]*'
            AND instr(version, '/') = 0 AND instr(version, char(92)) = 0 AND instr(version, char(0)) = 0),
    PRIMARY KEY (plugin_id, version)
);

PRAGMA user_version = 11;
COMMIT;
