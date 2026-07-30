-- plugin.db Schema v2 -> v3
-- 收紧插件类型约束，保留已有 Model/Host 记录，并增加源码 Demo Host 权威身份。

PRAGMA foreign_keys = OFF;
BEGIN IMMEDIATE;

ALTER TABLE model_info RENAME TO model_info_v2;
ALTER TABLE plugin_info RENAME TO plugin_info_v2;

CREATE TABLE plugin_info (
    plugin_id   INTEGER PRIMARY KEY AUTOINCREMENT CHECK (plugin_id > 0),
    type        TEXT NOT NULL CHECK (type IN ('model', 'host')),
    name        TEXT NOT NULL CHECK (length(trim(name)) > 0),
    version     TEXT NOT NULL CHECK (length(trim(version)) > 0),
    enabled     INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    created_at  TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),
    updated_at  TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),
    UNIQUE (type, name, version)
);

CREATE TABLE model_info (
    plugin_id         INTEGER PRIMARY KEY,
    function_type     TEXT NOT NULL CHECK (length(trim(function_type)) > 0),
    theory            TEXT NOT NULL DEFAULT '',
    institution       TEXT NOT NULL DEFAULT '',
    operating_system  TEXT NOT NULL DEFAULT '',
    FOREIGN KEY (plugin_id) REFERENCES plugin_info(plugin_id) ON DELETE CASCADE
);

INSERT INTO plugin_info (plugin_id, type, name, version, enabled, created_at, updated_at)
SELECT plugin_id, type, name, version, enabled, created_at, updated_at
FROM plugin_info_v2;

INSERT INTO model_info (plugin_id, function_type, theory, institution, operating_system)
SELECT plugin_id, function_type, theory, institution, operating_system
FROM model_info_v2;

DROP TABLE model_info_v2;
DROP TABLE plugin_info_v2;

CREATE INDEX idx_plugin_info_type ON plugin_info(type);
CREATE INDEX idx_plugin_info_enabled ON plugin_info(enabled);

INSERT INTO plugin_info (plugin_id, type, name, version, enabled)
VALUES (1001, 'host', 'demo_model', '1.0', 1);

PRAGMA user_version = 3;
COMMIT;
PRAGMA foreign_keys = ON;
