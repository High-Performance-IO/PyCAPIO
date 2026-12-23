"""Python's own functions, inside a CapioContext."""
import errno
import io
import multiprocessing
import os
import pathlib
import shutil
import stat
import subprocess
import sys

import pytest

from utils import CAPIO_DIR, VARIANT


def test_open_modes(context):
    @context
    def _():
        path = f"{CAPIO_DIR}/modes.txt"
        with open(path, "x") as f:
            assert f.write("one\ntwò\n") == 8
            assert (f.name, f.mode) == (path, "x")
        with pytest.raises(FileExistsError):
            open(path, "x")
        with open(path, "a") as f:
            f.write("three")
        with open(path) as f:
            assert next(f) == "one\n"
            assert f.tell() == 4
            assert f.read(3) == "twò"  # characters, not bytes
            assert f.readlines() == ["\n", "three"]
            assert f.read() == ""
            f.seek(4)
            assert f.readline() == "twò\n"
        assert f.closed()
        with pytest.raises(OSError):
            f.read()
        with open(path, "rb") as f:
            assert f.read(2) == b"on"
            assert f.readline() == b"e\n"
            assert f.read(2) == b"tw"  # smaller than what is buffered
            assert f.read() == "ò\nthree".encode()
        with open(path, "r+b") as f:
            assert f.readline() == b"one\n"
            f.write(b"T")  # after the line, not after what is buffered
        assert pathlib.Path(path).read_bytes().startswith(b"one\nTw")
        with open(path, "wb") as f:
            with pytest.raises(TypeError):
                f.write("text")
        with pytest.raises(ValueError):
            open(path, "rw")


def test_os_functions(context):
    originals = (os.stat, os.getcwd, os.path)

    @context
    def _():
        os.makedirs(f"{CAPIO_DIR}/tree/a/b")
        fd = os.open(f"{CAPIO_DIR}/tree/a/file", os.O_CREAT | os.O_RDWR, 0o600)
        assert os.write(fd, b"data") == 4
        os.fsync(fd)
        assert os.fstat(fd).st_size == 4
        os.lseek(fd, 0, os.SEEK_SET)
        assert os.read(fd, 10) == b"data"
        os.close(fd)
        assert os.stat(f"{CAPIO_DIR}/tree/a/file").st_size == 4
        assert os.access(f"{CAPIO_DIR}/tree/a/file", os.R_OK)
        os.chmod(f"{CAPIO_DIR}/tree/a/file", 0o640)
        assert stat.S_IMODE(os.stat(f"{CAPIO_DIR}/tree/a/file").st_mode) == 0o640
        os.replace(f"{CAPIO_DIR}/tree/a/file", f"{CAPIO_DIR}/tree/a/renamed")
        assert sorted(os.listdir(f"{CAPIO_DIR}/tree/a")) == ["b", "renamed"]

        before = os.getcwd()
        os.chdir(f"{CAPIO_DIR}/tree")
        assert os.getcwd() == f"{CAPIO_DIR}/tree"
        assert os.path.exists("a/renamed")
        with open("a/relative", "w") as f:
            f.write("x")
        os.chdir(before)
        assert os.getcwd() == before
        assert os.path.getsize(f"{CAPIO_DIR}/tree/a/relative") == 1

        entries = {entry.name: entry for entry in os.scandir(f"{CAPIO_DIR}/tree/a")}
        assert entries["b"].is_dir() and entries["renamed"].is_file()
        assert entries["renamed"].stat().st_size == 4
        os.remove(f"{CAPIO_DIR}/tree/a/renamed")
        assert os.path.join(CAPIO_DIR, "tree", "a") == f"{CAPIO_DIR}/tree/a"
        assert os.path.commonpath([f"{CAPIO_DIR}/a", f"{CAPIO_DIR}/b"]) == CAPIO_DIR
        assert os.path.isdir(pathlib.Path(f"{CAPIO_DIR}/tree"))
        assert not os.path.islink(f"{CAPIO_DIR}/tree")

    assert (os.stat, os.getcwd, os.path) == originals
    assert os.path.exists(f"{CAPIO_DIR}/tree") == (VARIANT == "fs")


def test_pathlib(context):
    @context
    def _():
        directory = pathlib.Path(CAPIO_DIR, "pathlib")
        directory.mkdir()
        path = directory / "file"
        path.write_text("text")
        assert path.read_text() == "text"
        assert path.exists() and path.is_file() and directory.is_dir()
        assert path.stat().st_size == 4
        path = path.rename(directory / "renamed")
        assert list(directory.iterdir()) == [path]
        assert list(directory.glob("*")) == [path]
        path.unlink()
        directory.rmdir()


def test_shutil(context):
    # CAPIO may manage /tmp here: /var/tmp is another directory
    outside = pathlib.Path(f"/var/tmp/pycapio_test_{os.getpid()}")
    outside.write_bytes(b"moved" * 100_000)
    try:
        @context
        def _():
            shutil.copyfile(outside, f"{CAPIO_DIR}/copied")
            assert os.stat(f"{CAPIO_DIR}/copied").st_size == 500_000
            shutil.copyfile(f"{CAPIO_DIR}/copied", f"{CAPIO_DIR}/again")
            with open(f"{CAPIO_DIR}/again", "rb") as f:
                assert f.read() == b"moved" * 100_000
            if VARIANT == "memory":
                with pytest.raises(OSError) as error:
                    os.rename(outside, f"{CAPIO_DIR}/renamed")
                assert error.value.errno == errno.EXDEV
            os.makedirs(f"{CAPIO_DIR}/rmtree/nested")
            with open(f"{CAPIO_DIR}/rmtree/nested/file", "w") as f:
                f.write("x")
            shutil.rmtree(f"{CAPIO_DIR}/rmtree")
            assert not os.access(f"{CAPIO_DIR}/rmtree", os.F_OK)
    finally:
        outside.unlink()


def test_fork(context):
    @context
    def _():
        with open(f"{CAPIO_DIR}/fork", "wb") as f:
            f.write(b"0123456789")
        inherited = os.open(f"{CAPIO_DIR}/fork", os.O_RDONLY)
        assert os.read(inherited, 2) == b"01"
        pid = os.fork()
        if pid == 0:
            status = 1
            try:
                if os.read(inherited, 3) == b"234":
                    with open(f"{CAPIO_DIR}/child", "w") as f:
                        f.write("from the child")
                    status = 0
            finally:
                os._exit(status)
        assert os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]) == 0
        with open(f"{CAPIO_DIR}/child") as f:
            assert f.read() == "from the child"

        process = multiprocessing.get_context("fork").Process(target=write_from_process)
        process.start()
        process.join(20)
        assert process.exitcode == 0
        with open(f"{CAPIO_DIR}/process") as f:
            assert f.read() == "from the process"


def write_from_process():
    with open(f"{CAPIO_DIR}/process", "w") as f:
        f.write("from the process")


def test_subprocess(context):
    """A child that execs is not a client, and does not disturb its parent."""

    @context
    def _():
        with open(f"{CAPIO_DIR}/before", "w") as f:
            f.write("a")
        assert subprocess.check_output([sys.executable, "-c", "print(1)"]) == b"1\n"
        with open(f"{CAPIO_DIR}/before") as f:
            assert f.read() == "a"


def test_outside_is_untouched(context):
    @context
    def _():
        with open(__file__) as f:
            assert isinstance(f, io.TextIOWrapper)
        assert os.stat(__file__).st_size > 0
