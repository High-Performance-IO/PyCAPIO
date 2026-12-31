"""Each system call that CAPIO handles, through the pycapio_* functions."""
import errno
import fcntl
import os
import stat
import sys
import tempfile
import threading

import pytest

from pycapio.internals import *

CREATE = FILE_MODES["O_CREAT"] | FILE_MODES["O_RDWR"]


@pytest.fixture
def file(capio):
    """A CAPIO file that holds b"0123456789", and its descriptor."""
    path = f"{capio}/posix.dat"
    fd = pycapio_open(path, CREATE, 0o640)
    assert pycapio_write(fd, b"0123456789") == 10
    pycapio_lseek(fd, 0)
    yield path, fd
    assert not os.path.exists(path)


def fails_with(code):
    return pytest.raises(OSError, check=lambda error: error.errno == code)


def test_is_capio(capio, file):
    path, fd = file
    assert pycapio_is_initialized()
    assert str(pycapio_get_capio_dir()) == os.path.realpath(capio)
    assert pycapio_is_capio_fd(fd) and not pycapio_is_capio_fd(0)
    assert pycapio_is_capio_path(path)
    assert not pycapio_is_capio_path("/usr/bin")
    assert not pycapio_is_capio_path(capio + "x/file")  # same prefix, another directory


def test_read_write_seek(file):
    _, fd = file
    assert pycapio_read(fd, 4) == b"0123"
    assert pycapio_lseek(fd, 0, os.SEEK_CUR) == 4
    assert pycapio_lseek(fd, -2, os.SEEK_END) == 8
    assert pycapio_read(fd, 100) == b"89"
    assert pycapio_read(fd, 100) == b""
    assert pycapio_lseek(fd, 2) == 2
    assert pycapio_write(fd, memoryview(b"AB")) == 2
    pycapio_lseek(fd, 0)
    assert pycapio_read(fd, 100) == b"01AB456789"
    with fails_with(errno.EINVAL):
        pycapio_lseek(fd, -1)


def test_vectored(file):
    _, fd = file
    first, second = bytearray(3), bytearray(4)
    assert pycapio_readv(fd, [first, second]) == 7
    assert (first, second) == (b"012", b"3456")
    pycapio_lseek(fd, 0)
    assert pycapio_writev(fd, [b"ab", b"", b"cd"]) == 4
    pycapio_lseek(fd, 0)
    assert pycapio_read(fd, 5) == b"abcd4"


def test_unsupported_on_capio_files(file):
    """CAPIO reports the calls that its memory variant does not implement."""
    _, fd = file
    with pytest.raises(NotImplementedError):
        pycapio_pread(fd, 1, 0)
    with pytest.raises(NotImplementedError):
        pycapio_preadv(fd, [bytearray(1)], 0)
    with pytest.raises(NotImplementedError):
        pycapio_sync_file_range(fd, 0, 1, 0)
    with fails_with(errno.EINVAL):
        pycapio_sendfile(fd, fd, 0, 1)
    with fails_with(errno.ENOTTY):
        pycapio_ioctl(fd, 0x541B)


def test_stat(file):
    path, fd = file
    mask = os.umask(0)
    os.umask(mask)
    info = pycapio_stat(path)
    assert isinstance(info, os.stat_result)
    assert stat.S_ISREG(info.st_mode)
    assert stat.S_IMODE(info.st_mode) == 0o640 & ~mask
    assert info.st_size == 10
    assert info.st_mtime == pytest.approx(info.st_mtime_ns / 1e9)
    assert info.st_mtime > 0
    for other in (pycapio_lstat(path), pycapio_fstat(fd)):
        assert (other.st_ino, other.st_size) == (info.st_ino, 10)
    extended = pycapio_statx(path)
    assert (extended["stx_ino"], extended["stx_size"]) == (info.st_ino, 10)
    assert pycapio_fstatfs(fd)["f_bsize"] > 0


def test_attributes(file):
    path, fd = file
    pycapio_chmod(path, 0o600)
    assert stat.S_IMODE(pycapio_stat(path).st_mode) == 0o600
    pycapio_fchmod(fd, 0o644)
    assert stat.S_IMODE(pycapio_stat(path).st_mode) == 0o644
    pycapio_chown(path, 1234, -1)
    pycapio_fchown(fd, -1, 5678)
    info = pycapio_stat(path)
    assert (info.st_uid, info.st_gid) == (1234, 5678)
    with fails_with(errno.ENOTSUP):
        pycapio_getxattr(path, "user.x")
    with fails_with(errno.ENOTSUP):
        pycapio_flistxattr(fd)
    with fails_with(errno.ENODATA):
        pycapio_fgetxattr(fd, "system.posix_acl_access")


def test_descriptors(file):
    _, fd = file
    copy = pycapio_dup(fd)
    assert pycapio_is_capio_fd(copy)
    assert pycapio_read(fd, 2) == b"01"
    assert pycapio_read(copy, 2) == b"23"  # they share the offset
    target = pycapio_dup2(fd, copy, inheritable=False)
    assert target == copy
    assert pycapio_fcntl(copy, fcntl.F_GETFD) == fcntl.FD_CLOEXEC
    assert pycapio_dup2(fd, fd) == fd
    assert pycapio_fcntl(fd, fcntl.F_GETFL) & os.O_ACCMODE == os.O_RDWR
    pycapio_close(copy)
    assert not pycapio_is_capio_fd(copy)
    with fails_with(errno.EBADF):
        pycapio_close(copy)
    copy = pycapio_fcntl(fd, fcntl.F_DUPFD_CLOEXEC, 100)
    assert copy >= 100
    if sys.platform == "darwin":
        with fails_with(errno.ENOSYS):
            pycapio_close_range(copy, copy)
        pycapio_close(copy)
    else:
        pycapio_close_range(copy, copy)
    assert not pycapio_is_capio_fd(copy)


def temporary_file():
    """A descriptor of a file out of CAPIO, whose directory is /tmp."""
    fd, path = tempfile.mkstemp(dir="/var/tmp")
    os.unlink(path)
    return fd


def test_copy(capio, file):
    _, fd = file
    copy = pycapio_open(f"{capio}/copy.dat", CREATE)
    assert pycapio_copy_file_range(fd, copy, 4, offset_src=2) == 4
    pycapio_lseek(copy, 0)
    assert pycapio_read(copy, 10) == b"2345"

    outside = temporary_file()
    try:
        assert pycapio_copy_file_range(fd, outside, 10) == 10
        assert os.pread(outside, 10, 0) == b"0123456789"
    finally:
        os.close(outside)


def test_open_flags(capio, file):
    path, _ = file
    with pytest.raises(FileExistsError):
        pycapio_open(path, CREATE | FILE_MODES["O_EXCL"])
    fd = pycapio_open(path, FILE_MODES["O_WRONLY"] | FILE_MODES["O_APPEND"])
    pycapio_write(fd, b"!")
    pycapio_close(fd)
    assert pycapio_stat(path).st_size == 11


def test_rename_and_unlink(capio, file):
    path, fd = file
    renamed = f"{capio}/renamed.dat"
    pycapio_rename(path, renamed)
    assert pycapio_access(renamed, os.F_OK)
    assert not pycapio_access(path, os.F_OK)
    with fails_with(errno.EXDEV):
        pycapio_rename(renamed, "/var/tmp/outside.dat")
    pycapio_close(fd)  # CAPIO keeps the name of a file that is still open
    pycapio_unlink(renamed)
    assert not pycapio_access(renamed, os.F_OK)
    with pytest.raises(FileNotFoundError) as error:
        pycapio_unlink(renamed)
    assert error.value.filename == renamed
    with fails_with(errno.EISDIR):  # and does not end the process
        pycapio_unlink(capio)


def test_directories(capio, file):
    directory = f"{capio}/directory"
    pycapio_mkdir(directory, 0o700)
    assert stat.S_ISDIR(pycapio_stat(directory).st_mode)
    with pytest.raises(FileExistsError):
        pycapio_mkdir(directory)
    names = [f"file_{i:03}" for i in range(150)]  # more than a read of the directory returns
    for name in names:
        pycapio_close(pycapio_open(f"{directory}/{name}", CREATE))
    assert sorted(pycapio_listdir(directory)) == names

    dir_fd = pycapio_open(directory, FILE_MODES["O_DIRECTORY"])
    assert pycapio_stat("file_000", dir_fd=dir_fd).st_size == 0
    pycapio_unlink("file_000", dir_fd=dir_fd)
    assert len(pycapio_listdir(directory)) == 149
    pycapio_mkdir("nested", dir_fd=dir_fd)
    pycapio_rmdir("nested", dir_fd=dir_fd)

    before = os.getcwd()
    pycapio_chdir(directory)
    try:
        assert pycapio_getcwd() == directory
        assert pycapio_access("file_001", os.F_OK)
        pycapio_chdir("..")
        assert pycapio_getcwd() == capio
        pycapio_fchdir(dir_fd)
        assert pycapio_getcwd() == directory
    finally:
        pycapio_chdir(before)
    assert pycapio_getcwd() == os.getcwd() == before


def test_umask(capio):
    previous = pycapio_umask(0o077)
    try:
        pycapio_close(pycapio_open(f"{capio}/masked.dat", CREATE, 0o666))
        assert stat.S_IMODE(pycapio_stat(f"{capio}/masked.dat").st_mode) == 0o600
    finally:
        assert pycapio_umask(previous) == 0o077


def test_kernel_files(capio):
    """The calls on what is not of CAPIO are the kernel's."""
    fd = temporary_file()
    try:
        assert pycapio_write(fd, b"kernel") == 6
        assert pycapio_pread(fd, 3, 1) == b"ern"
        assert pycapio_fstat(fd) == os.fstat(fd)
    finally:
        pycapio_close(fd)
    assert pycapio_stat("/usr").st_ino == os.stat("/usr").st_ino
    assert sorted(pycapio_listdir("/usr")) == sorted(os.listdir("/usr"))
    with pytest.raises(FileNotFoundError):
        pycapio_open("/usr/does-not-exist", FILE_MODES["O_RDONLY"])


def test_threads_share_descriptors(file):
    path, fd = file
    result = []

    def work():
        result.append(pycapio_read(fd, 4))
        pycapio_write(fd, b"xy")

    pycapio_read(fd, 2)
    thread = threading.Thread(target=work)
    thread.start()
    thread.join(10)
    assert result == [b"2345"]
    pycapio_lseek(fd, 0)
    assert pycapio_read(fd, 10) == b"012345xy89"


def test_reinit(capio):
    """A process can use CAPIO again after a teardown, with the same names only."""
    from utils import APP, WORKFLOW

    pycapio_teardown()
    assert not pycapio_is_initialized()
    pycapio_init(CAPIO_DIR=capio, CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME=APP)
    pycapio_close(pycapio_open(f"{capio}/again.dat", CREATE))
    pycapio_teardown()
    with pytest.raises(PyCAPIOException, match="already initialized"):
        pycapio_init(CAPIO_DIR=capio, CAPIO_WORKFLOW_NAME="another", CAPIO_APP_NAME=APP)
