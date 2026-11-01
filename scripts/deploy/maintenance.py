#!/usr/bin/env python3
"""维护文件事务的持久撤销记录；提交前崩溃回滚，提交后保留提交事实。"""

import json
import os
from pathlib import Path
import shutil
import uuid

from managed_process import atomic_record, read_record


JOURNAL_LIMIT = 4 * 1024 * 1024


def read_journal(path):
    return read_record(path, limit=JOURNAL_LIMIT)


class FileJournal:
    """一次文件事务的原件与发布标志；不拥有进程，不重放用户命令。"""

    def __init__(self, prefix, paths=None, *, created_directories=(), temporary_directories=()):
        self.prefix = Path(prefix).resolve()
        self.root = self.prefix / 'data/supervision'
        self.record = self.root / 'maintenance.json'
        self.directory = self.root / 'transactions' / uuid.uuid4().hex
        command = None
        try:
            command = (read_record(self.prefix / 'run/supervision.json').get('operation') or {}).get('id')
        except FileNotFoundError:
            pass
        self.value = {'version': 1, 'prefix': str(self.prefix), 'directory': str(self.directory), 'command_id': command,
                      'phase': 'prepared', 'files': [], 'created_directories': [], 'temporary_directories': []}
        self._planned = paths is not None
        for path in dict.fromkeys(Path(path).absolute() for path in (paths or ())):
            self.value['files'].append(self._entry(path, len(self.value['files'])))
        for path, staged in created_directories:
            path, staged = Path(path).absolute(), Path(staged)
            if path.exists() or path.is_symlink() or staged.is_symlink() or not staged.is_dir():
                raise ValueError('维护新目录必须尚未发布且暂存对象为普通目录：' + str(path))
            identity = staged.stat()
            self.value['created_directories'].append({'path': str(path), 'device': identity.st_dev,
                                                       'inode': identity.st_ino})
        for path in temporary_directories:
            path = Path(path).absolute()
            if path.is_symlink() or not path.is_dir():
                raise ValueError('维护暂存目录必须为普通目录：' + str(path))
            identity = path.stat()
            self.value['temporary_directories'].append({'path': str(path), 'device': identity.st_dev,
                                                         'inode': identity.st_ino})
        # 在创建备份或改变目标之前验证完整计划；最长阶段名同样计入预算。
        self._check_capacity(self.value)
        if self.record.exists():
            recover_files(self.prefix)
            previous = read_journal(self.record)
            old_directory = Path(previous['directory']).resolve()
            if old_directory.parent != (self.root / 'transactions').resolve():
                raise ValueError('维护备份目录超出本安装根')
            if old_directory.exists():
                shutil.rmtree(str(old_directory))
        self.directory.mkdir(parents=True, mode=0o700)
        for directory in (self.directory.parent, self.root, self.root.parent, self.prefix):
            _sync_directory(directory)
        for item in self.value['files']:
            self._backup(item)
        self._publish()

    @staticmethod
    def _entry(path, index):
        path = Path(path).absolute()
        present = path.exists() or path.is_symlink()
        if present and not path.is_symlink() and not path.is_file():
            raise ValueError('维护原件必须为文件或链接：' + str(path))
        original = path.lstat() if present else None
        return {'path': str(path), 'present': present, 'backup': str(index),
                'uid': original.st_uid if original else None, 'gid': original.st_gid if original else None}

    @staticmethod
    def _check_capacity(value):
        planned = {**value, 'phase': 'rolled_back'}
        if len((json.dumps(planned, ensure_ascii=False, allow_nan=False) + '\n').encode()) > JOURNAL_LIMIT:
            raise ValueError('维护记录超过 4 MiB，未改变目标文件')

    def _backup(self, item):
        if item['present']:
            backup = self.directory / item['backup']
            shutil.copy2(item['path'], str(backup), follow_symlinks=False)
            if not backup.is_symlink():
                with backup.open('rb') as stream:
                    os.fsync(stream.fileno())
            _sync_directory(self.directory)

    def _publish(self):
        atomic_record(self.record, self.value, limit=JOURNAL_LIMIT)

    def remember(self, path):
        path = Path(path).absolute()
        if any(item['path'] == str(path) for item in self.value['files']):
            return
        if self._planned:
            raise ValueError('维护目标未包含在完整事务计划中：' + str(path))
        item = self._entry(path, len(self.value['files']))
        candidate = {**self.value, 'files': [*self.value['files'], item]}
        self._check_capacity(candidate)
        self._backup(item)
        atomic_record(self.record, candidate, limit=JOURNAL_LIMIT)
        self.value = candidate

    def commit(self):
        # 文件与其目录先落盘，随后发布提交标记；标记不能领先于实际资产。
        for item in self.value['files']:
            _sync_target(Path(item['path']))
        for item in self.value['created_directories']:
            _sync_created_directory(item)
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
    for item in reversed(value.get('created_directories', [])):
        try:
            path = _created_directory(item)
            if path is not None:
                shutil.rmtree(str(path))
                _sync_directory(path.parent)
        except (OSError, ValueError) as error:
            failures.append(str(error))
    try:
        _cleanup_staging(value)
    except (OSError, ValueError) as error:
        failures.append(str(error))
    if failures:
        raise OSError('维护原件恢复未完成，保留备份并禁止启动：' + '; '.join(failures))


def _sync_directory(path):
    descriptor = os.open(str(path), os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def _created_directory(item):
    path = Path(item['path'])
    if not path.is_absolute():
        raise ValueError('维护新目录路径必须为绝对路径')
    if not path.exists() and not path.is_symlink():
        return None
    identity = path.lstat()
    if path.is_symlink() or not path.is_dir() or (identity.st_dev, identity.st_ino) != (item['device'], item['inode']):
        raise ValueError('维护新目录已被其他对象替换，保留现场：' + str(path))
    return path


def _cleanup_staging(value):
    for item in value.get('temporary_directories', []):
        path = _created_directory(item)
        if path is not None:
            shutil.rmtree(str(path))
            _sync_directory(path.parent)


def _sync_created_directory(item):
    path = _created_directory(item)
    if path is None:
        raise ValueError('维护新目录尚未发布：' + item['path'])
    for child in path.rglob('*'):
        if child.is_file() and not child.is_symlink():
            with child.open('rb') as stream:
                os.fsync(stream.fileno())
    directories = [child for child in path.rglob('*') if child.is_dir() and not child.is_symlink()]
    for directory in sorted(directories, key=lambda value: len(value.parts), reverse=True):
        _sync_directory(directory)
    _sync_directory(path)
    _sync_directory(path.parent)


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
        value = read_journal(path)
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
    created = value.get('created_directories', [])
    temporary = value.get('temporary_directories', [])
    if not isinstance(temporary, list):
        raise ValueError('维护暂存目录身份非法')
    if not isinstance(created, list) or any(
            not isinstance(item, dict) or not isinstance(item.get('path'), str)
            or type(item.get('device')) is not int or item['device'] < 0
            or type(item.get('inode')) is not int or item['inode'] <= 0 for item in [*created, *temporary]):
        raise ValueError('维护新目录身份非法')
    directory = Path(value['directory']).resolve()
    if directory.parent != (prefix / 'data/supervision/transactions').resolve():
        raise ValueError('维护备份目录超出本安装根')
    if value['phase'] == 'prepared':
        _restore(value)
        value['phase'] = 'rolled_back'
        atomic_record(path, value, limit=JOURNAL_LIMIT)
    if value['phase'] in {'committed', 'rolled_back'}:
        _cleanup_staging(value)
    return value['phase']
