#!/usr/bin/env python3
"""部署入口的 Python 3.7 标准库兼容操作；不修改全局标准库对象。"""

import asyncio
import contextvars
import functools


async def to_thread(function, *arguments, **keywords):
    """在线程中执行阻塞操作，传递调用上下文；取消等待不会中断已经开始的线程。"""
    context = contextvars.copy_context()
    operation = functools.partial(context.run, function, *arguments, **keywords)
    return await asyncio.get_running_loop().run_in_executor(None, operation)


def is_relative_to(path, root):
    """按路径组成判断包含关系；是否解析符号链接仍由调用边界决定。"""
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def unlink_if_exists(path):
    """只忽略文件已不存在；权限、目录类型和其他失败继续向调用者传播。"""
    try:
        path.unlink()
    except FileNotFoundError:
        pass
