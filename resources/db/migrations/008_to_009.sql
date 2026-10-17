-- 发布身份不再绑定包摘要；在离线副本中执行。
PRAGMA foreign_keys = ON;
BEGIN IMMEDIATE;
DROP TRIGGER plugin_release_digest_immutable;
ALTER TABLE plugin_release DROP COLUMN package_digest;
PRAGMA user_version = 9;
COMMIT;
