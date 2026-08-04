-- DCP 插件权威数据库 Schema v4
-- 仅保存静态身份；运行状态由 data/plugin_runtime.db 运维投影提供。
-- PluginIdentityResolver 只读查询：
--   SELECT plugin_id, enabled
--   FROM plugin
--   WHERE plugin_type=? AND name=? AND package_version=?;

PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

CREATE TABLE plugin (
    plugin_id       INTEGER PRIMARY KEY
                    CHECK (plugin_id > 0),

    plugin_type     TEXT NOT NULL
                    CHECK (plugin_type IN ('model', 'host')),

    name            TEXT NOT NULL
                    CHECK (
                        length(name) > 0
                        AND name = trim(name)
                    ),

    package_version TEXT NOT NULL
                    CHECK (
                        length(package_version) > 0
                        AND package_version = trim(package_version)
                    ),

    enabled         INTEGER NOT NULL
                    CHECK (enabled IN (0, 1)),

    UNIQUE (plugin_type, name, package_version)
);

PRAGMA user_version = 4;

COMMIT;
