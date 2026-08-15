-- DCP 插件权威数据库 Schema v5
-- 仅保存静态逻辑身份；运行状态由 data/plugin_runtime.db 运维投影提供。
-- PluginIdentityResolver 只读查询：
--   SELECT type, subtype, id, enabled
--   FROM plugin
--   WHERE type=? AND name=? AND package_version=?;

PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

CREATE TABLE plugin (
    type            TEXT NOT NULL
                    CHECK (type IN ('model', 'host')),

    subtype         TEXT NOT NULL DEFAULT ''
                    CHECK (
                        subtype = ''
                        OR (
                            length(subtype) BETWEEN 1 AND 64
                            AND substr(subtype, 1, 1) GLOB '[a-z0-9]'
                            AND subtype NOT GLOB '*[^a-z0-9_-]*'
                        )
                    ),

    id              INTEGER NOT NULL
                    CHECK (id > 0),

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

    PRIMARY KEY (type, subtype, id),
    UNIQUE (type, name, package_version)
);

PRAGMA user_version = 5;

COMMIT;
