#!/usr/bin/env python3
"""维护文件事务的持久撤销记录；提交前崩溃回滚，提交后保留提交事实。"""

import os
from pathlib import Path
import shutil
import uuid

from managed_process import atomic_record, read_record


class FileJournal:
    """一次文件事务的原件与发布标志；不拥有进程，不重放用户命令。"""

    def __init__(self, prefix):
        self.prefix = Path(prefix).resolve()
        self.root = self.prefix / 'data/supervision'
        self.record = self.root / 'maintenance.json'
        if self.record.exists():
            recover_files(self.prefix)
            previous = read_record(self.record)
            old_directory = Path(previous['directory']).resolve()
            if old_directory.parent != (self.root / 'transactions').resolve():
                raise ValueError('维护备份目录超出本安装根')
            if old_directory.exists():
                shutil.rmtree(str(old_directory))
        self.directory = self.root / 'transactions' / uuid.uuid4().hex
        self.directory.mkdir(parents=True, mode=0o700)
        for directory in (self.directory.parent, self.root, self.root.parent):
            descriptor = os.open(str(directory), os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(descriptor)
            finally:
                os.close(descriptor)
        command = None
        try:
            command = (read_record(self.prefix / 'run/supervision.json').get('operation') or {}).get('id')
        except FileNotFoundError:
            pass
        self.value = {'version': 1, 'prefix': str(self.prefix), 'directory': str(self.directory), 'command_id': command,
                      'phase': 'prepared', 'files': []}
        self._publish()

    def _publish(self):
        atomic_record(self.record, self.value)

    def remember(self, path):
        path = Path(path).absolute()
        if any(item['path'] == str(path) for item in self.value['files']):
            return
        present = path.exists() or path.is_symlink()
        backup = self.directory / str(len(self.value['files']))
        if present:
            if not path.is_symlink() and not path.is_file():
                raise ValueError('维护原件必须为文件或链接：' + str(path))
            shutil.copy2(str(path), str(backup), follow_symlinks=False)
            if not backup.is_symlink():
                with backup.open('rb') as stream:
                    os.fsync(stream.fileno())
            directory = os.open(str(self.directory), os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(directory)
            finally:
                os.close(directory)
        original = path.lstat() if present else None
        self.value['files'].append({'path': str(path), 'present': present, 'backup': backup.name,
                                   'uid': original.st_uid if original else None,
                                   'gid': original.st_gid if original else None})
        self._publish()

    def commit(self):
        # 文件与其目录先落盘，随后发布提交标记；标记不能领先于实际资产。
        for item in self.value['files']:
            _sync_target(Path(item['path']))
        self.value['phase'] = 'committed'
        self._publish()

    def rollback(self):
        self.begin_rollback()
        _restore(self.value)
        self.value['phase'] = 'rolled_back'
        self._publish()

    def begin_rollback(self):
        """在任何还原写入之前发布撤销意图；已提交的原件仍保留至事务结束。"""
        if self.value['phase'] != 'prepared':
            self.value['phase'] = 'prepared'
            self._publish()


def _restore(value):
    failures = []
    directory = Path(value['directory'])
    for item in reversed(value['files']):
        path = Path(item['path'])
        backup = directory / item['backup']
        if backup.parent != directory or not path.is_absolute():
            raise ValueError('维护记录中的备份或目标路径非法')
        try:
            if item['present'] and not (backup.is_file() or backup.is_symlink()):
                raise ValueError('维护备份缺失：' + str(backup))
            if path.is_symlink() or path.exists():
                if not path.is_symlink() and not path.is_file():
                    raise ValueError('维护目标已变成目录：' + str(path))
                path.unlink()
            if item['present']:
                path.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(str(backup), str(path), follow_symlinks=False)
                original = path.lstat()
                if (original.st_uid, original.st_gid) != (item['uid'], item['gid']):
                    os.chown(str(path), item['uid'], item['gid'], follow_symlinks=False)
            _sync_target(path)
        except (OSError, ValueError) as error:
            failures.append(str(error))
    if failures:
        raise OSError('维护原件恢复未完成，保留备份并禁止启动：' + '; '.join(failures))


def _sync_target(path):
    if path.is_file() and not path.is_symlink():
        with path.open('rb') as stream:
            os.fsync(stream.fileno())
    if not path.parent.exists():
        return
    descriptor = os.open(str(path.parent), os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def recover_files(prefix):
    prefix = Path(prefix).resolve()
    path = prefix / 'data/supervision/maintenance.json'
    try:
        value = read_record(path)
    except FileNotFoundError:
        return None
    if value.get('prefix') != str(prefix):
        raise ValueError('维护记录不属于本安装根')
    if value.get('phase') not in {'prepared', 'committed', 'rolled_back'} or not isinstance(value.get('files'), list):
        raise ValueError('维护记录阶段或文件清单非法')
    for item in value['files']:
        if (not isinstance(item, dict) or not isinstance(item.get('path'), str)
                or type(item.get('present')) is not bool or not isinstance(item.get('backup'), str)
                or (item['present'] and (type(item.get('uid')) is not int or type(item.get('gid')) is not int
                                        or item['uid'] < 0 or item['gid'] < 0))):
            raise ValueError('维护记录中的原件身份非法')
    directory = Path(value['directory']).resolve()
    if directory.parent != (prefix / 'data/supervision/transactions').resolve():
        raise ValueError('维护备份目录超出本安装根')
    if value['phase'] == 'prepared':
        _restore(value)
        value['phase'] = 'rolled_back'
        atomic_record(path, value)
    return value['phase']
