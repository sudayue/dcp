-- plugin.db Schema v3 -> v4
-- 将静态身份收敛为单表五字段，保留全部 plugin_id、类型、名称、包版本和 enabled。
-- model_info、时间戳和多余索引不属于当前静态身份合同。

PRAGMA foreign_keys = OFF;
BEGIN IMMEDIATE;

CREATE TABLE plugin_v4 (
    plugin_id       INTEGER PRIMARY KEY
                    CHECK (plugin_id > 0),
    plugin_type     TEXT NOT NULL
                    CHECK (plugin_type IN ('model', 'host')),
    name            TEXT NOT NULL
                    CHECK (length(name) > 0 AND name = trim(name)),
    package_version TEXT NOT NULL
                    CHECK (
                        length(package_version) > 0
                        AND package_version = trim(package_version)
                    ),
    enabled         INTEGER NOT NULL
                    CHECK (enabled IN (0, 1)),
    UNIQUE (plugin_type, name, package_version)
);

INSERT INTO plugin_v4 (
    plugin_id,
    plugin_type,
    name,
    package_version,
    enabled
)
SELECT
    plugin_id,
    type,
    name,
    version,
    enabled
FROM plugin_info;

DROP TABLE model_info;
DROP TABLE plugin_info;

ALTER TABLE plugin_v4 RENAME TO plugin;

PRAGMA user_version = 4;
COMMIT;
PRAGMA foreign_keys = ON;
