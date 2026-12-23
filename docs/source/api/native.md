# Native API

Several names exported from {doc}`internals` (and re-exported at the top level)
are implemented in C++ and exposed to Python through pybind11 — the compiled
`pycapio._pycapio` extension. The table below maps each Python name to the C++
entity that implements it; follow the links for the full, source-generated
reference on the {doc}`../cpp/index` page.

| Python name              | C++ entity                  | Reference |
| ------------------------ | --------------------------- | --------- |
| `PyCapioTextIOWrapper`   | `IOWrapper<IOMode::Text>`   | {cpp:class}`IOWrapper` |
| `PyCapioBinaryIOWrapper` | `IOWrapper<IOMode::Binary>` | {cpp:class}`IOWrapper` |
| `PyCapioPath`            | `OsPath`                    | {cpp:class}`OsPath` |
| `DirEntry`               | `CapioDirEntry`             | {cpp:class}`CapioDirEntry` |
| `PyCapioScandirWrapper`  | `ScandirIteratorWrapper`    | {cpp:class}`ScandirIteratorWrapper` |
| `PyCAPIOException`        | `PyCapioException`          | {cpp:class}`PyCapioException` |

| Python function                       | C++ function          | Reference |
| ------------------------------------- | --------------------- | --------- |
| `pycapio_init`                        | `libcapio_init`       | {cpp:func}`libcapio_init` |
| `pycapio_teardown`                    | `libcapio_teardown`   | {cpp:func}`libcapio_teardown` |
| `pycapio_get_capio_dir`               | `libcapio_get_capio_dir` | {cpp:func}`libcapio_get_capio_dir` |
| `pycapio_variant`                     | `libcapio_variant`    | {cpp:func}`libcapio_variant` |
| `pycapio_is_capio_path`               | `libcapio_is_capio_path` | {cpp:func}`libcapio_is_capio_path` |
| `pycapio_is_capio_fd`                 | `libcapio_is_capio_fd` | {cpp:func}`libcapio_is_capio_fd` |
| every other `pycapio_*`               | `libcapio_syscall`    | {cpp:func}`libcapio_syscall` |

## System calls

CAPIO keeps a table with a handler for each system call it supports. Its
interception library looks up in it every call that the process makes. PyCAPIO
compiles the same handlers, and `libcapio_syscall` looks up the calls that come
from Python: a call that CAPIO does not handle goes to the kernel.

CAPIO builds the handlers twice, for its two variants. So does PyCAPIO:
`_capio_memory.so` and `_capio_fs.so` are next to the extension, and
`pycapio_init` loads the one that its `variant` parameter names.

| Domain      | Functions |
| ----------- | --------- |
| Descriptors | `pycapio_open`, `pycapio_close`, `pycapio_close_range`, `pycapio_dup`, `pycapio_dup2`, `pycapio_fcntl`, `pycapio_ioctl`, `pycapio_lseek` |
| Data        | `pycapio_read`, `pycapio_readv`, `pycapio_pread`, `pycapio_preadv`, `pycapio_write`, `pycapio_writev`, `pycapio_copy_file_range`, `pycapio_sendfile`, `pycapio_splice`, `pycapio_sync_file_range`, `pycapio_fsync`, `pycapio_flush` |
| Metadata    | `pycapio_stat`, `pycapio_lstat`, `pycapio_fstat`, `pycapio_statx`, `pycapio_fstatfs`, `pycapio_access`, `pycapio_chmod`, `pycapio_fchmod`, `pycapio_chown`, `pycapio_fchown`, `pycapio_getxattr`, `pycapio_fgetxattr`, `pycapio_flistxattr` |
| Directories | `pycapio_mkdir`, `pycapio_rmdir`, `pycapio_unlink`, `pycapio_rename`, `pycapio_listdir`, `pycapio_chdir`, `pycapio_fchdir`, `pycapio_getcwd` |
| Process     | `pycapio_umask`, `pycapio_execve` |

`io_uring`, that CAPIO also handles, has no Python interface. `fork` is handled
by the {func}`~pycapio.fork_proxy` of `os.fork`.

## Behaviour summary

**IO wrappers.** `PyCapioTextIOWrapper` and `PyCapioBinaryIOWrapper` are the
`Text` and `Binary` instantiations of the same `IOWrapper` class template. They
implement the file-object protocol (`read`, `readline`, `readlines`, `write`,
`writelines`, `seek`, `tell`, `flush`, `close`, iteration and context-manager support)
on top of a CAPIO file descriptor. Text wrappers return `str`; binary wrappers
return `bytes`.

**`PyCapioPath`.** A drop-in replacement for {mod}`os.path` whose queries are
answered by CAPIO for paths inside the CAPIO directory, installed in place of
`os.path` while a `CapioContext` is active.

**Directory scanning.** `PyCapioScandirWrapper` iterates a CAPIO directory and
yields `DirEntry` objects, mirroring {func}`os.scandir` and `os.DirEntry`.

The full rendered reference for all of these lives on the {doc}`../cpp/index`
page.
