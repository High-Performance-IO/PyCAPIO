"""Python's own functions, inside a CapioContext."""
import errno
import io
import json
import multiprocessing
import os
import pathlib
import shutil
import stat
import subprocess
import sys

import pytest

from pycapio import CapioContext
from utils import APP, WORKFLOW

CAPIO_DIR = "/tmp"


@pytest.fixture
def context(tmp_path):
    """Run a function in a CapioContext, as the producer of all the files.

    To any other application, CAPIO answers a stat of a missing file only once it is created.
    """
    config = tmp_path / "capio_cl.json"
    config.write_text(json.dumps({
        "name": WORKFLOW, "IO_Graph": [{"name": APP, "input_stream": [], "output_stream": ["*"]}]}))
    return lambda func: CapioContext(capio_dir=CAPIO_DIR, app_name=APP, workflow_name=WORKFLOW,
                                     capio_cl_configuration_file=str(config))(func)()


def test_open_modes(context):
    @context
    def _():
        path = "/tmp/modes.txt"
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
        os.makedirs("/tmp/tree/a/b")
        fd = os.open("/tmp/tree/a/file", os.O_CREAT | os.O_RDWR, 0o600)
        assert os.write(fd, b"data") == 4
        os.fsync(fd)
        assert os.fstat(fd).st_size == 4
        os.lseek(fd, 0, os.SEEK_SET)
        assert os.read(fd, 10) == b"data"
        os.close(fd)
        assert os.stat("/tmp/tree/a/file").st_size == 4
        assert os.access("/tmp/tree/a/file", os.R_OK)
        os.chmod("/tmp/tree/a/file", 0o640)
        assert stat.S_IMODE(os.stat("/tmp/tree/a/file").st_mode) == 0o640
        os.replace("/tmp/tree/a/file", "/tmp/tree/a/renamed")
        assert sorted(os.listdir("/tmp/tree/a")) == ["b", "renamed"]

        before = os.getcwd()
        os.chdir("/tmp/tree")
        assert os.getcwd() == "/tmp/tree"
        assert os.path.exists("a/renamed")
        with open("a/relative", "w") as f:
            f.write("x")
        os.chdir(before)
        assert os.getcwd() == before
        assert os.path.getsize("/tmp/tree/a/relative") == 1

        entries = {entry.name: entry for entry in os.scandir("/tmp/tree/a")}
        assert entries["b"].is_dir() and entries["renamed"].is_file()
        assert entries["renamed"].stat().st_size == 4
        os.remove("/tmp/tree/a/renamed")
        assert os.path.join("/tmp", "tree", "a") == "/tmp/tree/a"
        assert os.path.commonpath(["/tmp/a", "/tmp/b"]) == "/tmp"
        assert os.path.isdir(pathlib.Path("/tmp/tree"))
        assert not os.path.islink("/tmp/tree")

    assert (os.stat, os.getcwd, os.path) == originals
    assert not os.path.exists("/tmp/tree")


def test_pathlib(context):
    @context
    def _():
        directory = pathlib.Path("/tmp/pathlib")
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
    # CAPIO manages /tmp here: /var/tmp is another directory
    outside = pathlib.Path(f"/var/tmp/pycapio_test_{os.getpid()}")
    outside.write_bytes(b"moved" * 100_000)
    try:
        @context
        def _():
            shutil.copyfile(outside, "/tmp/copied")
            assert os.stat("/tmp/copied").st_size == 500_000
            shutil.copyfile("/tmp/copied", "/tmp/again")
            with open("/tmp/again", "rb") as f:
                assert f.read() == b"moved" * 100_000
            with pytest.raises(OSError) as error:
                os.rename(outside, "/tmp/renamed")
            assert error.value.errno == errno.EXDEV
            os.makedirs("/tmp/rmtree/nested")
            with open("/tmp/rmtree/nested/file", "w") as f:
                f.write("x")
            shutil.rmtree("/tmp/rmtree")
            assert not os.access("/tmp/rmtree", os.F_OK)
    finally:
        outside.unlink()


def test_fork(context):
    @context
    def _():
        with open("/tmp/fork", "wb") as f:
            f.write(b"0123456789")
        inherited = os.open("/tmp/fork", os.O_RDONLY)
        assert os.read(inherited, 2) == b"01"
        pid = os.fork()
        if pid == 0:
            status = 1
            try:
                if os.read(inherited, 3) == b"234":
                    with open("/tmp/child", "w") as f:
                        f.write("from the child")
                    status = 0
            finally:
                os._exit(status)
        assert os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]) == 0
        with open("/tmp/child") as f:
            assert f.read() == "from the child"

        process = multiprocessing.get_context("fork").Process(target=write_from_process)
        process.start()
        process.join(20)
        assert process.exitcode == 0
        with open("/tmp/process") as f:
            assert f.read() == "from the process"


def write_from_process():
    with open("/tmp/process", "w") as f:
        f.write("from the process")


def test_subprocess(context):
    """A child that execs is not a client, and does not disturb its parent."""

    @context
    def _():
        with open("/tmp/before", "w") as f:
            f.write("a")
        assert subprocess.check_output([sys.executable, "-c", "print(1)"]) == b"1\n"
        with open("/tmp/before") as f:
            assert f.read() == "a"


def test_outside_is_untouched(context):
    @context
    def _():
        with open(__file__) as f:
            assert isinstance(f, io.TextIOWrapper)
        assert os.stat(__file__).st_size > 0
