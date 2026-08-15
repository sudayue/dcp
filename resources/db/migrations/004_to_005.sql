-- plugin.db Schema v4 -> v5

PRAGMA foreign_keys = OFF;
BEGIN IMMEDIATE;

CREATE TABLE plugin_v5 (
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
                    CHECK (length(name) > 0 AND name = trim(name)),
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

INSERT INTO plugin_v5 (type, subtype, id, name, package_version, enabled)
SELECT plugin_type, '', plugin_id, name, package_version, enabled
FROM plugin;

DROP TABLE plugin;
ALTER TABLE plugin_v5 RENAME TO plugin;

PRAGMA user_version = 5;
COMMIT;
PRAGMA foreign_keys = ON;
