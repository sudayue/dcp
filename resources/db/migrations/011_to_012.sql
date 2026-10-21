-- 静态身份 Schema 11 -> 12：完整保留 plugin 六列身份，移除静态发布版本表。
-- 迁移工具先校验冻结的 Schema 11，原库和全部历史发布保留在迁移备份中。
PRAGMA foreign_keys = ON;
BEGIN IMMEDIATE;
DROP TABLE plugin_release;
PRAGMA user_version = 12;
COMMIT;
