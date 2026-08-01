-- DCP 插件权威数据库 Schema v3（对应整改方案 §5.1）
-- 仅定义结构，不包含基线数据；基线数据见 plugin_data.sql。
-- 注意：PRAGMA foreign_keys 为连接级设置，任何组件打开数据库后都必须重新执行。
-- 依赖方：PluginIdentityResolver（src/plugins/Identity/）通过
--   SELECT plugin_id, enabled FROM plugin_info WHERE type=? AND name=? AND version=?
-- 进行只读身份解析，依赖 UNIQUE(type, name, version) 约束保证单行返回，
-- 并要求 PRAGMA user_version = 3 作为 Schema 兼容门禁。

PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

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

CREATE INDEX idx_plugin_info_type ON plugin_info(type);
CREATE INDEX idx_plugin_info_enabled ON plugin_info(enabled);

PRAGMA user_version = 3;
COMMIT;
