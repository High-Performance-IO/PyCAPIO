"""Top-level package for PyCAPIO.

PyCAPIO brings transparent data streaming to file-based Python workflows by
*monkey patching* Python's built-in I/O entry points (:func:`open`,
:func:`os.mkdir`, :func:`os.scandir`, ...) and routing any access that targets
the configured CAPIO directory through the native CAPIO server instead of the
operating system.

The public surface of this module is intentionally small:

* :func:`CapioContext` -- a decorator that initialises CAPIO and patches the
  built-in I/O functions for the duration of the decorated call.
* the ``*_proxy`` callables (:func:`open_proxy`, :func:`mkdir_proxy`, ...) --
  drop-in replacements for the corresponding built-ins that dispatch to CAPIO
  when a path lives inside the CAPIO directory and fall back to the original
  implementation otherwise.

Everything else re-exported here (``pycapio_open``, ``PyCapioPath``,
``FILE_MODES``, the IO wrappers, ...) comes from the compiled extension and is
documented in the *Native API* section.

The extension is built once for each variant of CAPIO, as CAPIO builds its
client: :mod:`pycapio._pycapio_memory` keeps the files of the CAPIO directory in
the memory of the server, :mod:`pycapio._pycapio_fs` in the directory itself.
The environment variable ``CAPIO_VARIANT`` chooses, before :mod:`pycapio` is
imported: ``memory`` (default) or ``fs``. A process uses only one.

Example:
    Intercept only the I/O performed inside a single function::

        from pycapio import CapioContext

        @CapioContext(capio_dir=".", app_name="reader",
                      workflow_name="example_workflow")
        def read(path):
            with open(path, "r") as f:
                return f.read()
"""

import atexit
import builtins
import errno
import fcntl
import glob
import io
import os
import pathlib
import posix
import posixpath
import sys
import warnings
from functools import wraps
from typing import Any

if os.environ.get("CAPIO_VARIANT", "memory") == "memory":
    from ._pycapio_memory import *
    from ._pycapio_memory import _fd_path, _fork_child, _fork_parent, _fork_prepare, _resolve
elif os.environ["CAPIO_VARIANT"] == "fs":
    from ._pycapio_fs import *
    from ._pycapio_fs import _fd_path, _fork_child, _fork_parent, _fork_prepare, _resolve
else:
    raise ImportError(f"CAPIO_VARIANT={os.environ['CAPIO_VARIANT']!r} is not a variant of CAPIO: "
                      "use 'memory' or 'fs'")

# The child of any fork needs a CAPIO client of its own, and does not own the server
os.register_at_fork(after_in_child=_fork_child)


def _abspath(path):
    """:func:`os.path.abspath`, from the current directory of CAPIO."""
    path = os.fspath(path)
    if not posixpath.isabs(path):
        directory = pycapio_getcwd()
        path = posixpath.join(os.fsencode(directory) if isinstance(path, bytes) else directory, path)
    return posixpath.normpath(path)


def _relpath(path, start=None):
    """:func:`os.path.relpath`, from the current directory of CAPIO."""
    if not path:
        raise ValueError("no path specified")
    path = os.fspath(path)
    start = (b"." if isinstance(path, bytes) else ".") if start is None else os.fspath(start)
    return posixpath.relpath(_abspath(path), _abspath(start))


def _realpath(path, **kwargs):
    """:func:`os.path.realpath`. It does not wait for a CAPIO file to be created, unless ``strict``."""
    if not pycapio_is_capio_path(path):
        return posixpath.realpath(path, **kwargs)
    if kwargs.get("strict", False) is True:
        pycapio_stat(path)
    resolved = _native_realpath(path)
    return os.fsencode(resolved) if isinstance(os.fspath(path), bytes) else resolved


def _path_query(name: str):
    """A function of PyCapioPath that takes a descriptor too, as the one of :mod:`os.path`."""
    native, original = getattr(PyCapioPath, name), getattr(posixpath, name)

    @wraps(original)
    def query(path):
        return original(path) if isinstance(path, int) else native(path)

    return query


# PyCapioPath takes the place of os.path. The functions that only work on the names are the original
# ones, and so are those it does not implement, which reach CAPIO through the proxies of os
_native_realpath = PyCapioPath.realpath
_path_functions = {name: _path_query(name)
                   for name in ("exists", "isfile", "isdir", "getsize", "getmtime")}
_path_functions |= {"abspath": _abspath, "relpath": _relpath, "realpath": _realpath}
for _name in ("basename", "dirname", "isabs", "join", "normcase", "normpath", "split", "splitext"):
    _path_functions[_name] = getattr(posixpath, _name)
for _name in vars(posixpath):
    if not _name.startswith("__") and not hasattr(PyCapioPath, _name):
        _path_functions[_name] = getattr(posixpath, _name)
for _name, _value in _path_functions.items():
    setattr(PyCapioPath, _name, staticmethod(_value) if callable(_value) else _value)


def _truncate(self, size=None):
    """Change the size of the file to ``size`` bytes, by default up to the current position.

    CAPIO cannot do it in memory, where it fails unless the file has that size already.
    """
    if not self.writable():
        raise io.UnsupportedOperation("truncate")
    if size is None:
        size = self.tell()
    if pycapio_variant() == "fs":
        os.ftruncate(self.fileno(), size)
    elif pycapio_fstat(self.fileno()).st_size != size:
        raise io.UnsupportedOperation("CAPIO cannot change the size of a file in memory")
    return size


PyCapioTextIOWrapper.truncate = PyCapioBinaryIOWrapper.truncate = _truncate


def _dump_context() -> dict[str, Any]:
    """Capture the currently installed built-in I/O callables.

    Returns:
        A mapping from dotted built-in name (for example ``"builtins.open"``)
        to the callable currently bound to it. This snapshot is used to
        restore the originals once a :func:`CapioContext` region exits.
    """
    return {name: getattr(module, name.split(".")[1]) for name, (module, _) in _PATCHES.items()}


def _replace(name: str, function):
    """Bind the callable that ``_PATCHES`` lists as ``name`` to ``function``."""
    owner = _PATCHES[name][0]
    setattr(owner, name.split(".")[1],
            staticmethod(function) if isinstance(owner, type) else function)


def _restore_context(context: dict[str, Any]):
    """Reinstate the original built-in I/O callables.

    Args:
        context: A snapshot previously produced by :func:`_dump_context`.
    """
    for name, original in context.items():
        _replace(name, original)
    if builtins.open is not open_proxy:  # it still is, after a context inside another one
        _replace_kept_open(open_proxy, _BUILTIN_STACK["builtins.open"])


def _replace_kept_open(old, new):
    """Replace the :func:`open` that some modules, if they are imported, took from the built-ins."""
    kept = [(vars(sys.modules[module]), name) for module, name in (
        ("bz2", "_builtin_open"), ("tarfile", "bltn_open"), ("tokenize", "_builtin_open"))
        if module in sys.modules]
    # numpy.savetxt and numpy.loadtxt
    openers = getattr(sys.modules.get("numpy.lib._datasource"), "_file_openers", None)
    kept.append((getattr(openers, "_file_openers", {}), None))
    for namespace, name in kept:
        if namespace.get(name) is old:
            namespace[name] = new


def _patch_context():
    """Replace the built-in I/O callables with their CAPIO-aware proxies.

    After this call, :func:`open` and the functions of :mod:`os` listed in
    ``_PATCHES`` route through the matching ``*_proxy`` function, and
    :data:`os.path` is swapped for the native :class:`PyCapioPath`
    implementation.
    """
    for name, (_, proxy) in _PATCHES.items():
        _replace(name, proxy)
    _replace_kept_open(_BUILTIN_STACK["builtins.open"], open_proxy)


_context_arguments: dict[str, str] = {}
"""The names that the first :func:`CapioContext` of this process was given."""

py_capio_initialized = False
"""bool: ``True`` once :func:`pycapio_init` has run in this process.

CAPIO is initialised at most once per process; the first
:func:`CapioContext` invocation flips this flag so later ones reuse the running
server.
"""


def _is_capio(path, dir_fd=None) -> bool:
    """Whether CAPIO handles ``path``, which may also be a descriptor."""
    if isinstance(path, int):
        return pycapio_is_capio_fd(path)
    if not isinstance(path, (str, bytes, os.PathLike)):
        return False
    return pycapio_is_capio_path(path) if dir_fd is None else pycapio_is_capio_path(path, dir_fd)


def _given(**kwargs) -> dict[str, Any]:
    """The keyword arguments that are not ``None``, the default of :mod:`os` for a ``dir_fd``."""
    return {name: value for name, value in kwargs.items() if value is not None}


def scandir_proxy(path="."):
    """CAPIO-aware replacement for :func:`os.scandir`.

    Args:
        path: Directory to scan.

    Returns:
        A :class:`PyCapioScandirWrapper` when ``path`` resolves inside the
        active CAPIO directory, otherwise the result of the original
        :func:`os.scandir`.
    """
    if _is_capio(path):
        return PyCapioScandirWrapper(_fd_path(path) if isinstance(path, int) else path)
    return _BUILTIN_STACK["os.scandir"](path)


def _open_flags(mode: str) -> int:
    """Translate the ``mode`` of :func:`open` into POSIX open flags."""
    kinds = [kind for kind in "rwax" if kind in mode]
    if len(kinds) != 1 or set(mode) - set("rwaxbt+") or len(set(mode)) != len(mode) \
            or ("b" in mode and "t" in mode):
        raise ValueError(f"invalid mode: {mode!r}")
    kind = kinds[0]
    flags = FILE_MODES["O_CLOEXEC"]
    if "+" in mode:
        flags |= FILE_MODES["O_RDWR"]
    else:
        flags |= FILE_MODES["O_RDONLY" if kind == "r" else "O_WRONLY"]
    return flags | {
        "r": 0,
        "w": FILE_MODES["O_CREAT"] | FILE_MODES["O_TRUNC"],
        "a": FILE_MODES["O_CREAT"] | FILE_MODES["O_APPEND"],
        "x": FILE_MODES["O_CREAT"] | FILE_MODES["O_EXCL"],
    }[kind]


def open_proxy(*args, **kwargs):
    """CAPIO-aware replacement for the built-in :func:`open`.

    The Python ``mode`` string (``"r"``, ``"w+"``, ``"ab"``, ...) is translated
    into the corresponding open flags (see :data:`FILE_MODES`) before delegating
    to :func:`pycapio_open`. ``buffering``, ``encoding``, ``errors``, ``newline``
    and ``opener`` have no effect on a CAPIO file: text is always UTF-8.

    The original :func:`open` is used unchanged when the file is not a CAPIO
    path, nor a CAPIO descriptor returned by :func:`os.open`.

    Args:
        *args: Positional arguments accepted by :func:`open`; ``args[0]`` is the
            path and the optional ``args[1]`` is the mode.
        **kwargs: Keyword arguments accepted by :func:`open` (notably ``mode``).

    Returns:
        A :class:`PyCapioBinaryIOWrapper` for binary modes (``"b"``) or a
        :class:`PyCapioTextIOWrapper` for text modes when the path is handled by
        CAPIO; otherwise a standard file object from the built-in :func:`open`.
    """
    file = args[0] if args else kwargs.get("file")
    if not _is_capio(file):
        return _BUILTIN_STACK["builtins.open"](*args, **kwargs)

    mode = kwargs.get("mode", args[1] if len(args) > 1 else "r")
    flags = _open_flags(mode)
    fd = file if isinstance(file, int) else pycapio_open(file, flags, 0o666)
    wrapper = PyCapioBinaryIOWrapper(fd) if "b" in mode else PyCapioTextIOWrapper(fd)
    wrapper.name, wrapper.mode = file, mode  # as in the files of Python: shutil reads the name
    return wrapper


def mkdir_proxy(path_val, mode=0o777, *, dir_fd=None):
    """CAPIO-aware replacement for :func:`os.mkdir`.

    Args:
        path_val: Directory to create.
        mode: Permission bits applied to the new directory.
        dir_fd: Directory a relative ``path_val`` starts from.
    """
    if _is_capio(path_val, dir_fd):
        return pycapio_mkdir(path_val, mode, **_given(dir_fd=dir_fd))
    return _BUILTIN_STACK["os.mkdir"](path_val, mode, dir_fd=dir_fd)


def makedirs_proxy(path_val, mode=0o777, exist_ok=False):
    """CAPIO-aware replacement for :func:`os.makedirs`.

    Args:
        path_val: Directory path to create, with its missing parents.
        mode: Permission bits applied to the new directory.
        exist_ok: Do not fail if the directory exists already.
    """
    if not _is_capio(path_val):
        return _BUILTIN_STACK["os.makedirs"](path_val, mode, exist_ok)

    # Without asking whether the parents exist: CAPIO may wait for a missing one to be created. Its
    # directory exists, but in memory it may not be on the file system
    root = str(pycapio_get_capio_dir())
    missing = []
    target = _resolve(os.fsdecode(path_val))
    while target != root:
        missing.append(target)
        target = os.path.dirname(target)
    for directory in reversed(missing):
        try:
            pycapio_mkdir(directory, mode if directory == missing[0] else 0o777)
        except FileExistsError:
            if directory == missing[0] and not exist_ok:
                raise
    if not missing and not exist_ok:
        raise FileExistsError(errno.EEXIST, os.strerror(errno.EEXIST), path_val)


def listdir_proxy(dirpath="."):
    """CAPIO-aware replacement for :func:`os.listdir`.

    Args:
        dirpath: Directory whose entries should be listed.

    Returns:
        A list of entry names. Inside the CAPIO directory the names come from
        :func:`pycapio_listdir`; outside it the original :func:`os.listdir` is
        used.
    """
    if dirpath is None:
        dirpath = "."
    if _is_capio(dirpath):
        return pycapio_listdir(_fd_path(dirpath) if isinstance(dirpath, int) else dirpath)
    return _BUILTIN_STACK["os.listdir"](dirpath)


def stat_proxy(path, *, dir_fd=None, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.stat`."""
    if not _is_capio(path, dir_fd):
        return _BUILTIN_STACK["os.stat"](path, dir_fd=dir_fd, follow_symlinks=follow_symlinks)
    if isinstance(path, int):
        return pycapio_fstat(path)
    return pycapio_stat(path, follow_symlinks=follow_symlinks, **_given(dir_fd=dir_fd))


def lstat_proxy(path, *, dir_fd=None):
    """CAPIO-aware replacement for :func:`os.lstat`."""
    if _is_capio(path, dir_fd):
        return pycapio_lstat(path, **_given(dir_fd=dir_fd))
    return _BUILTIN_STACK["os.lstat"](path, dir_fd=dir_fd)


def access_proxy(path, mode, *, dir_fd=None, effective_ids=False, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.access`."""
    if _is_capio(path, dir_fd):
        return pycapio_access(path, mode, **_given(dir_fd=dir_fd))
    return _BUILTIN_STACK["os.access"](path, mode, dir_fd=dir_fd, effective_ids=effective_ids,
                                       follow_symlinks=follow_symlinks)


def chmod_proxy(path, mode, **kwargs):
    """CAPIO-aware replacement for :func:`os.chmod`."""
    dir_fd = kwargs.get("dir_fd")
    if not _is_capio(path, dir_fd):
        return _BUILTIN_STACK["os.chmod"](path, mode, **kwargs)
    if isinstance(path, int):
        return pycapio_fchmod(path, mode)
    return pycapio_chmod(path, mode, **_given(dir_fd=dir_fd))


def chown_proxy(path, uid, gid, *, dir_fd=None, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.chown`."""
    if not _is_capio(path, dir_fd):
        return _BUILTIN_STACK["os.chown"](path, uid, gid, dir_fd=dir_fd,
                                          follow_symlinks=follow_symlinks)
    if isinstance(path, int):
        return pycapio_fchown(path, uid, gid)
    return pycapio_chown(path, uid, gid, follow_symlinks=follow_symlinks, **_given(dir_fd=dir_fd))


def _in_memory(path, dir_fd=None) -> bool:
    return pycapio_variant() == "memory" and _is_capio(path, dir_fd)


def utime_proxy(path, times=None, *, ns=None, dir_fd=None, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.utime`.

    CAPIO does not keep the times of the files in memory: the given ones are ignored, so that
    :func:`shutil.copy2` works. Without any, it fails, and :meth:`pathlib.Path.touch` then creates
    the file.
    """
    if _in_memory(path, dir_fd):
        if times is None and ns is None:
            raise OSError(errno.ENOTSUP, os.strerror(errno.ENOTSUP), path)
        return None
    if ns is not None:
        return _BUILTIN_STACK["os.utime"](path, ns=ns, dir_fd=dir_fd,
                                          follow_symlinks=follow_symlinks)
    return _BUILTIN_STACK["os.utime"](path, times, dir_fd=dir_fd, follow_symlinks=follow_symlinks)


def listxattr_proxy(path=None, *, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.listxattr`: files in memory have no attributes."""
    if _in_memory(path):
        return []
    return _BUILTIN_STACK["os.listxattr"](path, follow_symlinks=follow_symlinks)


def setxattr_proxy(path, attribute, value, flags=0, *, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.setxattr`, which files in memory do not support."""
    if _in_memory(path):
        raise OSError(errno.ENOTSUP, os.strerror(errno.ENOTSUP), path)
    return _BUILTIN_STACK["os.setxattr"](path, attribute, value, flags,
                                         follow_symlinks=follow_symlinks)


def chflags_proxy(path, flags, follow_symlinks=True):
    """CAPIO-aware replacement for :func:`os.chflags`, which files in memory do not support."""
    if _in_memory(path):
        raise OSError(errno.ENOTSUP, os.strerror(errno.ENOTSUP), path)
    return _BUILTIN_STACK["os.chflags"](path, flags, follow_symlinks)


def fcopyfile_proxy(in_fd, out_fd, flags):
    """CAPIO-aware replacement for the copy that :mod:`shutil` uses on macOS.

    The kernel cannot copy files in memory: :mod:`shutil` then reads and writes them.
    """
    if pycapio_variant() == "memory" and (pycapio_is_capio_fd(in_fd)
                                          or pycapio_is_capio_fd(out_fd)):
        raise OSError(errno.ENOTSUP, os.strerror(errno.ENOTSUP))
    return _BUILTIN_STACK["posix._fcopyfile"](in_fd, out_fd, flags)


def rmdir_proxy(path, *, dir_fd=None):
    """CAPIO-aware replacement for :func:`os.rmdir`."""
    if _is_capio(path, dir_fd):
        return pycapio_rmdir(path, **_given(dir_fd=dir_fd))
    return _BUILTIN_STACK["os.rmdir"](path, dir_fd=dir_fd)


def unlink_proxy(path, *, dir_fd=None):
    """CAPIO-aware replacement for :func:`os.unlink` and :func:`os.remove`."""
    if _is_capio(path, dir_fd):
        return pycapio_unlink(path, **_given(dir_fd=dir_fd))
    return _BUILTIN_STACK["os.unlink"](path, dir_fd=dir_fd)


def rename_proxy(src, dst, *, src_dir_fd=None, dst_dir_fd=None):
    """CAPIO-aware replacement for :func:`os.rename` and :func:`os.replace`.

    A rename into or out of the CAPIO directory fails with ``EXDEV``, as between
    two file systems, if CAPIO files are in memory: :func:`shutil.move` then
    copies the file.
    """
    if _is_capio(src, src_dir_fd) or _is_capio(dst, dst_dir_fd):
        return pycapio_rename(src, dst, **_given(src_dir_fd=src_dir_fd, dst_dir_fd=dst_dir_fd))
    return _BUILTIN_STACK["os.rename"](src, dst, src_dir_fd=src_dir_fd, dst_dir_fd=dst_dir_fd)


def os_open_proxy(path, flags, mode=0o777, *, dir_fd=None):
    """CAPIO-aware replacement for :func:`os.open`."""
    if _is_capio(path, dir_fd):
        # The descriptors that Python opens are not inheritable
        return pycapio_open(path, flags | os.O_CLOEXEC, mode, **_given(dir_fd=dir_fd))
    return _BUILTIN_STACK["os.open"](path, flags, mode, dir_fd=dir_fd)


def dup_proxy(fd):
    """CAPIO-aware replacement for :func:`os.dup`."""
    if pycapio_is_capio_fd(fd):
        return pycapio_fcntl(fd, fcntl.F_DUPFD_CLOEXEC, 0)  # not inheritable, as in Python
    return _BUILTIN_STACK["os.dup"](fd)


def dup2_proxy(fd, fd2, inheritable=True):
    """CAPIO-aware replacement for :func:`os.dup2`."""
    if pycapio_is_capio_fd(fd) or pycapio_is_capio_fd(fd2):
        return pycapio_dup2(fd, fd2, inheritable)
    return _BUILTIN_STACK["os.dup2"](fd, fd2, inheritable)


def sendfile_proxy(out_fd, in_fd, offset, count, *args, **kwargs):
    """CAPIO-aware replacement for :func:`os.sendfile`."""
    if pycapio_is_capio_fd(out_fd) or pycapio_is_capio_fd(in_fd):
        return pycapio_sendfile(out_fd, in_fd, offset, count)
    return _BUILTIN_STACK["os.sendfile"](out_fd, in_fd, offset, count, *args, **kwargs)


def copy_file_range_proxy(src, dst, count, offset_src=None, offset_dst=None):
    """CAPIO-aware replacement for :func:`os.copy_file_range`."""
    if pycapio_is_capio_fd(src) or pycapio_is_capio_fd(dst):
        return pycapio_copy_file_range(src, dst, count, offset_src, offset_dst)
    return _BUILTIN_STACK["os.copy_file_range"](src, dst, count, offset_src, offset_dst)


def _descriptor_proxy(name: str, native):
    """Make the proxy of a function of :mod:`os` whose first argument is a descriptor."""

    def proxy(fd, *args, **kwargs):
        if isinstance(fd, int) and pycapio_is_capio_fd(fd):
            return native(fd, *args, **kwargs)
        return _BUILTIN_STACK[name](fd, *args, **kwargs)

    proxy.__name__ = proxy.__qualname__ = name.split(".")[1] + "_proxy"
    proxy.__doc__ = f"CAPIO-aware replacement for :func:`{name}`."
    return proxy


def _isatty(fd):
    return False


def fork_proxy():
    """CAPIO-aware replacement for :func:`os.fork`: the child inherits the CAPIO descriptors."""
    _fork_prepare()
    pid = -1
    try:
        pid = _BUILTIN_STACK["os.fork"]()
    finally:
        if pid != 0:
            _fork_parent(pid)
    return pid


def _exit_proxy(status):
    """CAPIO-aware replacement for :func:`os._exit`, which skips the teardown of PyCAPIO."""
    pycapio_teardown()
    _BUILTIN_STACK["os._exit"](status)


def _make_patches() -> dict[str, tuple[Any, Any]]:
    """The built-in callables to replace: dotted name -> (module, proxy)."""
    patches = {
        "builtins.open": (builtins, open_proxy),
        "io.open": (io, open_proxy),
        "os.path": (os, PyCapioPath),
        "os._exit": (os, _exit_proxy),
        "os.access": (os, access_proxy),
        "os.chdir": (os, _path_or_descriptor_chdir),
        "os.chflags": (os, chflags_proxy),
        "os.chmod": (os, chmod_proxy),
        "os.chown": (os, chown_proxy),
        "os.copy_file_range": (os, copy_file_range_proxy),
        "os.dup": (os, dup_proxy),
        "os.dup2": (os, dup2_proxy),
        "os.fork": (os, fork_proxy),
        "os.getcwd": (os, pycapio_getcwd),
        "os.listdir": (os, listdir_proxy),
        "os.listxattr": (os, listxattr_proxy),
        "os.lstat": (os, lstat_proxy),
        "os.makedirs": (os, makedirs_proxy),
        "os.mkdir": (os, mkdir_proxy),
        "os.open": (os, os_open_proxy),
        "os.remove": (os, unlink_proxy),
        "os.rename": (os, rename_proxy),
        "os.replace": (os, rename_proxy),
        "os.rmdir": (os, rmdir_proxy),
        "os.scandir": (os, scandir_proxy),
        "os.sendfile": (os, sendfile_proxy),
        "os.setxattr": (os, setxattr_proxy),
        "os.stat": (os, stat_proxy),
        "os.umask": (os, pycapio_umask),
        "os.unlink": (os, unlink_proxy),
        "os.utime": (os, utime_proxy),
        "posix._fcopyfile": (posix, fcopyfile_proxy),
    }
    for name, native in {
        "os.close": pycapio_close,
        "os.fchdir": pycapio_fchdir,
        "os.fchmod": pycapio_fchmod,
        "os.fchown": pycapio_fchown,
        "os.fdatasync": pycapio_fsync,
        "os.fstat": pycapio_fstat,
        "os.fsync": pycapio_fsync,
        "os.isatty": _isatty,
        "os.lseek": pycapio_lseek,
        "os.pread": pycapio_pread,
        "os.preadv": pycapio_preadv,
        "os.read": pycapio_read,
        "os.readv": pycapio_readv,
        "os.write": pycapio_write,
        "os.writev": pycapio_writev,
    }.items():
        patches[name] = (os, _descriptor_proxy(name, native))
    # In Python 3.10, pathlib keeps the functions it uses in an object, taken when it is imported
    accessor = getattr(pathlib, "_normal_accessor", None)
    for name in ("chmod", "getcwd", "listdir", "mkdir", "open", "rename", "replace", "rmdir",
                 "scandir", "stat", "unlink"):
        if hasattr(accessor, name):
            patches[f"pathlib.{name}"] = (accessor, patches[
                "io.open" if name == "open" else f"os.{name}"][1])
    # So does its glob in Python 3.13
    globber = getattr(glob, "_StringGlobber", None)
    if getattr(globber, "scandir", None) is os.scandir:
        patches["glob.scandir"] = (globber, scandir_proxy)
    # Python may be built without some of them
    return {name: patch for name, patch in patches.items()
            if hasattr(patch[0], name.split(".")[1])}


def _path_or_descriptor_chdir(path):
    """CAPIO-aware replacement for :func:`os.chdir`.

    It goes through CAPIO also outside the CAPIO directory, to leave it.
    """
    if isinstance(path, int):
        return pycapio_fchdir(path)
    if pycapio_variant() == "memory" and pycapio_is_capio_path("."):
        path = _abspath(path)  # the kernel does not know the directory that the path starts from
    return pycapio_chdir(path)


_PATCHES = _make_patches()

_BUILTIN_STACK = _dump_context()

# Other modules, such as shutil, look here for what a function of os supports
for _supported in (os.supports_dir_fd, os.supports_effective_ids, os.supports_fd,
                   os.supports_follow_symlinks):
    _supported.update([_proxy for _name, (_, _proxy) in _PATCHES.items()
                       if _name.startswith("os.") and _name != "os.path"
                       and _BUILTIN_STACK[_name] in _supported])

__all__ = [name for name in globals() if not name.startswith("_")
           and name not in ("atexit", "builtins", "errno", "fcntl", "glob", "io", "os", "pathlib", "posixpath",
                            "sys", "warnings", "wraps", "Any")] \
          + ["CapioContext"]


def CapioContext(*,
                 capio_dir=".",
                 app_name=CAPIO_DEFAULT_APP_NAME,
                 workflow_name=CAPIO_DEFAULT_WORKFLOW_NAME,
                 silent=True,
                 server_exec_path="capio_server",
                 capio_cl_configuration_file="",
                 await_server_timeout_seconds=10,
                 teardown_server=True,
                 variant=None
                 ):
    """Decorator factory that runs a function with CAPIO interception enabled.

    On first use within a process this initialises CAPIO (starting/attaching to
    the CAPIO server) and registers teardown via :mod:`atexit`. For every call
    of the decorated function it swaps the built-in I/O callables for their
    CAPIO-aware proxies, runs the function, and restores the originals
    afterwards -- so interception is scoped to the decorated call only.

    All arguments are keyword-only.

    Args:
        capio_dir: Root directory managed by CAPIO. I/O on paths *inside* this
            directory is intercepted; everything else falls back to the standard
            library. Defaults to ``"."``.
        app_name: Logical application name reported to CAPIO. Defaults to
            :data:`CAPIO_DEFAULT_APP_NAME`.
        workflow_name: Logical workflow name reported to CAPIO. Defaults to
            :data:`CAPIO_DEFAULT_WORKFLOW_NAME`.
        silent: When ``True`` (default) sets the ``SILENT`` environment variable
            to ``"ON"`` to suppress CAPIO server chatter.
        server_exec_path: Path or name of the CAPIO server executable. Defaults
            to ``"capio_server"``.
        capio_cl_configuration_file: Optional path to a CAPIO-CL configuration
            file. Empty string means no configuration file.
        await_server_timeout_seconds: How long to wait for the CAPIO server to
            become ready before giving up. Defaults to ``10``.
        teardown_server: When ``True`` (default) the CAPIO server, if this process
            started it, is torn down at process exit. If other PyCAPIO processes
            are using it, the last of them does it.
        variant: The variant that the function expects, ``"memory"`` or ``"fs"``:
            :class:`PyCAPIOException` if the process uses the other one. The
            environment variable ``CAPIO_VARIANT`` chooses it, before
            :mod:`pycapio` is imported. ``"memory"`` (default) keeps the files of
            the CAPIO directory in the memory of the server, and never on disk;
            ``"fs"`` in the directory itself, which must exist, while CAPIO makes
            the readers wait for the data. All the applications of a workflow
            must use the same one: CAPIO ends a process that does not. ``None``
            (default) takes the one of the process.

    Returns:
        A decorator that wraps the target function with CAPIO setup,
        I/O patching and cleanup.

    Example:
        ::

            @CapioContext(capio_dir="./data", app_name="writer")
            def produce(path, payload):
                with open(path, "w") as f:
                    f.write(payload)
    """
    def _CapioContext(func):
        @wraps(func)
        def wrapper(*args, **kwargs):
            os.environ["SILENT"] = "ON" if silent else "OFF"

            global py_capio_initialized, _context_arguments
            arguments = {"capio_dir": str(_abspath(capio_dir)), "app_name": app_name,
                         "workflow_name": workflow_name}
            if variant is not None and variant != pycapio_variant():
                raise PyCAPIOException(f"This process uses the {pycapio_variant()} variant of CAPIO: "
                                       f"set CAPIO_VARIANT={variant} before PyCAPIO is imported to "
                                       f"use the {variant} one")
            if not py_capio_initialized:
                pycapio_init(CAPIO_DIR=capio_dir,
                             CAPIO_WORKFLOW_NAME=workflow_name,
                             CAPIO_APP_NAME=app_name,
                             capio_server_exec_path=server_exec_path,
                             capio_cl_configuration_file=capio_cl_configuration_file,
                             await_server_timeout_seconds=await_server_timeout_seconds)
                py_capio_initialized = True
                _context_arguments = arguments
                atexit.register(pycapio_teardown, teardown_server)
            else:
                for name, value in arguments.items():
                    if value != _context_arguments.get(name, value):
                        warnings.warn(f"{name}={value!r} is ignored: this process already uses CAPIO "
                                      f"with {name}={_context_arguments[name]!r}, and cannot change "
                                      "it. Use another process", RuntimeWarning, stacklevel=2)

            context = _dump_context()
            _patch_context()

            try:
                return func(*args, **kwargs)
            finally:
                _restore_context(context)

        return wrapper

    return _CapioContext
