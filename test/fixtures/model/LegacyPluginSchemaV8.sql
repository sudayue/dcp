-- DCP 静态插件登记 Schema v8；Model 身份来自目录组合键。
-- 未知包内容的旧登记保留 NULL 摘要，必须经显式登记绑定后才允许启动。
PRAGMA foreign_keys = ON;
BEGIN IMMEDIATE;

CREATE TABLE plugin (
    plugin_id TEXT NOT NULL PRIMARY KEY
        CHECK (length(plugin_id) BETWEEN 1 AND 128
            AND substr(plugin_id, 1, 1) GLOB '[a-z]'
            AND plugin_id NOT GLOB '*[^a-z0-9._-]*' AND instr(plugin_id, char(0)) = 0),
    display_name TEXT NOT NULL
        CHECK (length(display_name) BETWEEN 1 AND 512 AND display_name = trim(display_name)
            AND instr(display_name, char(0)) = 0 AND instr(display_name, char(10)) = 0
            AND instr(display_name, char(13)) = 0),
    adapter TEXT NOT NULL
        CHECK (adapter = '' OR (length(adapter) BETWEEN 1 AND 128
            AND substr(adapter, 1, 1) GLOB '[a-z]' AND adapter NOT GLOB '*[^a-z0-9._-]*'
            AND instr(adapter, char(0)) = 0)),
    function_type TEXT,
    model_id TEXT,
    UNIQUE(function_type, model_id),
    CHECK ((adapter = 'model' AND function_type IS NOT NULL AND model_id IS NOT NULL
            AND length(function_type) BETWEEN 1 AND 128
            AND substr(function_type, 1, 1) GLOB '[a-z]'
            AND function_type NOT GLOB '*[^a-z0-9._-]*'
            AND length(model_id) BETWEEN 1 AND 128 AND substr(model_id, 1, 1) GLOB '[1-9]'
            AND model_id NOT GLOB '*[^0-9]*'
            AND plugin_id = 'model.' || function_type || '.' || model_id)
        OR (adapter != 'model' AND function_type IS NULL AND model_id IS NULL))
);

CREATE TABLE plugin_release (
    plugin_id TEXT NOT NULL REFERENCES plugin(plugin_id) ON DELETE CASCADE,
    version TEXT NOT NULL
        CHECK (length(version) BETWEEN 1 AND 128 AND version NOT GLOB '*[^!-~]*'
            AND instr(version, '/') = 0 AND instr(version, char(92)) = 0 AND instr(version, char(0)) = 0),
    package_digest TEXT
        CHECK (package_digest IS NULL OR (length(package_digest) = 64
            AND package_digest NOT GLOB '*[^0-9a-f]*' AND instr(package_digest, char(0)) = 0)),
    external_name TEXT
        CHECK (external_name IS NULL OR (length(external_name) BETWEEN 1 AND 512
            AND external_name = trim(external_name) AND instr(external_name, char(0)) = 0)),
    external_version TEXT
        CHECK (external_version IS NULL OR (length(external_version) BETWEEN 1 AND 128
            AND external_version NOT GLOB '*[^!-~]*' AND instr(external_version, '/') = 0
            AND instr(external_version, char(92)) = 0 AND instr(external_version, char(0)) = 0)),
    PRIMARY KEY (plugin_id, version),
    CHECK ((external_name IS NULL) = (external_version IS NULL))
);

CREATE TRIGGER plugin_release_digest_immutable
BEFORE UPDATE OF package_digest ON plugin_release
WHEN OLD.package_digest IS NOT NULL AND (NEW.package_digest IS NULL OR NEW.package_digest != OLD.package_digest)
BEGIN
    SELECT RAISE(ABORT, '同一插件版本的包摘要不能覆盖');
END;

PRAGMA user_version = 8;
COMMIT;
