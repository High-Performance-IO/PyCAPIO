"""Low-level CAPIO primitives re-exported from the native extension.

This subpackage exposes the raw building blocks that the high-level
:mod:`pycapio` proxies are built on top of. Import it when you need to write
custom I/O modules that talk to the CAPIO server directly::

    from pycapio.internals import *

All names below are defined in the compiled extension of the variant that
``CAPIO_VARIANT`` chose (see :mod:`pycapio`), and documented in detail under *Native API*. There is a
``pycapio_*`` function for each system call that CAPIO handles. It takes the
arguments of its namesake in :mod:`os`, and raises :class:`OSError` when it
fails, or :class:`NotImplementedError` when CAPIO does not support the call on a
CAPIO file. On any other file it does what the kernel does.

Exported names:

``CAPIO_DEFAULT_APP_NAME``
    Default application name used when none is supplied.
``CAPIO_DEFAULT_WORKFLOW_NAME``
    Default workflow name used when none is supplied.
``DirEntry``
    A single entry yielded while scanning a CAPIO directory.
``FILE_MODES``
    Mapping of POSIX open-flag names to their integer values.
``PyCAPIOException``
    Raised when CAPIO cannot be used, e.g. if its server does not start.
``PyCapioBinaryIOWrapper``
    File-like wrapper for binary CAPIO streams.
``PyCapioPath``
    CAPIO-aware replacement of :mod:`os.path`.
``PyCapioScandirWrapper``
    Iterator over the contents of a CAPIO directory.
``PyCapioTextIOWrapper``
    File-like wrapper for text CAPIO streams.
``pycapio_access``
    Test the access to a path, as :func:`os.access`.
``pycapio_chdir``
    Change the current directory, also to a CAPIO one.
``pycapio_chmod``
    Change the permissions of a path.
``pycapio_chown``
    Change the owner of a path.
``pycapio_close``
    Close a descriptor.
``pycapio_close_range``
    Close a range of descriptors.
``pycapio_copy_file_range``
    Copy bytes between files, on the server if both are CAPIO files.
``pycapio_dup``
    Duplicate a descriptor.
``pycapio_dup2``
    Duplicate a descriptor onto another one.
``pycapio_execve``
    Replace the program, which inherits the CAPIO descriptors.
``pycapio_fchdir``
    Change the current directory to the one of a descriptor.
``pycapio_fchmod``
    Change the permissions of a descriptor.
``pycapio_fchown``
    Change the owner of a descriptor.
``pycapio_fcntl``
    Operate on a descriptor, with an integer argument.
``pycapio_fgetxattr``
    Read an extended attribute of a descriptor.
``pycapio_flistxattr``
    List the extended attributes of a descriptor.
``pycapio_flush``
    Send the server the data still in the write cache.
``pycapio_fstat``
    Metadata of a descriptor, as an :class:`os.stat_result`.
``pycapio_fstatfs``
    Metadata of the file system of a descriptor, as a dictionary.
``pycapio_fsync``
    Make what was written to a descriptor durable.
``pycapio_variant``
    The CAPIO variant of this process: ``"memory"`` or ``"fs"``.
``pycapio_get_capio_dir``
    Return the active CAPIO directory.
``pycapio_getcwd``
    Return the current directory.
``pycapio_getxattr``
    Read an extended attribute of a path.
``pycapio_init``
    Initialise CAPIO and start/attach to the server.
``pycapio_ioctl``
    Control a device, with an integer argument.
``pycapio_is_capio_fd``
    Whether a descriptor is of a CAPIO file.
``pycapio_is_capio_path``
    Whether CAPIO handles a path.
``pycapio_is_initialized``
    Whether CAPIO is initialised in this process.
``pycapio_listdir``
    Names of the entries of a directory.
``pycapio_lseek``
    Move the offset of a descriptor.
``pycapio_lstat``
    Metadata of a path, not following symbolic links.
``pycapio_mkdir``
    Create a directory.
``pycapio_open``
    Open a file and return its descriptor.
``pycapio_pread``
    Read at an offset.
``pycapio_preadv``
    Read into buffers at an offset.
``pycapio_read``
    Read from a descriptor.
``pycapio_readv``
    Read into buffers.
``pycapio_rename``
    Rename a file or a directory.
``pycapio_rmdir``
    Remove a directory.
``pycapio_sendfile``
    Copy bytes between descriptors.
``pycapio_splice``
    Move bytes to or from a pipe.
``pycapio_stat``
    Metadata of a path, as an :class:`os.stat_result`.
``pycapio_statx``
    Extended metadata of a path, as a dictionary.
``pycapio_sync_file_range``
    Sync a part of a file.
``pycapio_teardown``
    Tear down CAPIO (optionally stopping the server).
``pycapio_umask``
    Set the umask.
``pycapio_unlink``
    Remove a file.
``pycapio_write``
    Write to a descriptor.
``pycapio_writev``
    Write buffers.
"""

from .. import (
    CAPIO_DEFAULT_APP_NAME,
    CAPIO_DEFAULT_WORKFLOW_NAME,
    DirEntry,
    FILE_MODES,
    PyCAPIOException,
    PyCapioBinaryIOWrapper,
    PyCapioPath,
    PyCapioScandirWrapper,
    PyCapioTextIOWrapper,
    pycapio_access,
    pycapio_chdir,
    pycapio_chmod,
    pycapio_chown,
    pycapio_close,
    pycapio_close_range,
    pycapio_copy_file_range,
    pycapio_dup,
    pycapio_dup2,
    pycapio_execve,
    pycapio_fchdir,
    pycapio_fchmod,
    pycapio_fchown,
    pycapio_fcntl,
    pycapio_fgetxattr,
    pycapio_flistxattr,
    pycapio_flush,
    pycapio_fstat,
    pycapio_fstatfs,
    pycapio_fsync,
    pycapio_get_capio_dir,
    pycapio_getcwd,
    pycapio_getxattr,
    pycapio_init,
    pycapio_ioctl,
    pycapio_is_capio_fd,
    pycapio_is_capio_path,
    pycapio_is_initialized,
    pycapio_listdir,
    pycapio_lseek,
    pycapio_lstat,
    pycapio_mkdir,
    pycapio_open,
    pycapio_pread,
    pycapio_preadv,
    pycapio_read,
    pycapio_readv,
    pycapio_rename,
    pycapio_rmdir,
    pycapio_sendfile,
    pycapio_splice,
    pycapio_stat,
    pycapio_statx,
    pycapio_sync_file_range,
    pycapio_teardown,
    pycapio_umask,
    pycapio_unlink,
    pycapio_variant,
    pycapio_write,
    pycapio_writev
)

__all__ = [
    "CAPIO_DEFAULT_APP_NAME",
    "CAPIO_DEFAULT_WORKFLOW_NAME",
    "DirEntry",
    "FILE_MODES",
    "PyCAPIOException",
    "PyCapioBinaryIOWrapper",
    "PyCapioPath",
    "PyCapioScandirWrapper",
    "PyCapioTextIOWrapper",
    "pycapio_access",
    "pycapio_chdir",
    "pycapio_chmod",
    "pycapio_chown",
    "pycapio_close",
    "pycapio_close_range",
    "pycapio_copy_file_range",
    "pycapio_dup",
    "pycapio_dup2",
    "pycapio_execve",
    "pycapio_fchdir",
    "pycapio_fchmod",
    "pycapio_fchown",
    "pycapio_fcntl",
    "pycapio_fgetxattr",
    "pycapio_flistxattr",
    "pycapio_flush",
    "pycapio_fstat",
    "pycapio_fstatfs",
    "pycapio_fsync",
    "pycapio_get_capio_dir",
    "pycapio_getcwd",
    "pycapio_getxattr",
    "pycapio_init",
    "pycapio_ioctl",
    "pycapio_is_capio_fd",
    "pycapio_is_capio_path",
    "pycapio_is_initialized",
    "pycapio_listdir",
    "pycapio_lseek",
    "pycapio_lstat",
    "pycapio_mkdir",
    "pycapio_open",
    "pycapio_pread",
    "pycapio_preadv",
    "pycapio_read",
    "pycapio_readv",
    "pycapio_rename",
    "pycapio_rmdir",
    "pycapio_sendfile",
    "pycapio_splice",
    "pycapio_stat",
    "pycapio_statx",
    "pycapio_sync_file_range",
    "pycapio_teardown",
    "pycapio_umask",
    "pycapio_unlink",
    "pycapio_variant",
    "pycapio_write",
    "pycapio_writev"
]
