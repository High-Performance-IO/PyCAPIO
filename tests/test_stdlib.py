"""Python's own functions, inside a CapioContext."""
import bz2
import errno
import hashlib
import importlib.util
import io
import multiprocessing
import os
import pathlib
import shutil
import stat
import subprocess
import sys
import tarfile
import zipfile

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
        assert f.closed is True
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


def test_file_protocol(context):
    """The methods that other modules ask the files for."""
    @context
    def _():
        path = f"{CAPIO_DIR}/protocol"
        with open(path, "wb") as f:
            assert (f.closed, f.readable(), f.writable(), f.seekable()) == (False, False, True, True)
            assert not f.isatty()
            assert f.write(bytearray(b"byte")) == 4
            assert f.write(memoryview(b"-array")[1:]) == 5
            with pytest.raises(BufferError):
                f.write(memoryview(b"abcd")[::2])
            with pytest.raises(TypeError):
                f.write([1, 2])
            assert f.truncate() == 9
        with pytest.raises(ValueError):
            f.seekable()
        with open(path, "rb") as f:
            assert (f.readable(), f.writable()) == (True, False)
            buffer = bytearray(6)
            assert f.readinto(buffer) == 6 and buffer == b"bytear"
            assert f.read1() == b"ray"
            assert f.read1(5) == b"" and f.readinto(buffer) == 0
            f.seek(0)
            assert f.read1(4) == b"byte" and f.read(1) == b"a" and f.tell() == 5
            with pytest.raises(io.UnsupportedOperation):
                f.truncate(0)
            f.seek(0)
            assert io.TextIOWrapper(f, encoding="latin-1").read() == "bytearray"
        with open(path) as f:
            assert (f.encoding, f.errors, f.readable()) == ("utf-8", "strict", True)
        with open(path, "r+b") as f:
            assert f.readable() and f.writable()
            if VARIANT == "fs":
                assert f.truncate(4) == 4
                assert os.fstat(f.fileno()).st_size == 4
            else:
                with pytest.raises(io.UnsupportedOperation):
                    f.truncate(4)


def test_archives(context):
    @context
    def _():
        archive = f"{CAPIO_DIR}/archive.zip"
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as f:
            f.writestr("name", "content" * 10_000)
            f.writestr("other", "x")
        with zipfile.ZipFile(archive) as f:
            assert f.testzip() is None and f.namelist() == ["name", "other"]
            assert f.read("name") == b"content" * 10_000
        for mode in ("", "gz", "bz2"):
            path = f"{CAPIO_DIR}/archive.tar.{mode}"
            with tarfile.open(path, f"w:{mode}") as f:
                info = tarfile.TarInfo("name")
                info.size = 7
                f.addfile(info, io.BytesIO(b"content"))
            with tarfile.open(path) as f:
                assert f.extractfile("name").read() == b"content"
            assert os.path.basename(path) in os.listdir(CAPIO_DIR)
        with bz2.open(f"{CAPIO_DIR}/file.bz2", "wb") as f:
            f.write(b"content")
        with bz2.open(f"{CAPIO_DIR}/file.bz2") as f:
            assert f.read() == b"content"
        if hasattr(hashlib, "file_digest"):
            with open(archive, "rb") as f:
                digest = hashlib.file_digest(f, "sha256").digest()
            with open(archive, "rb") as f:
                assert digest == hashlib.sha256(f.read()).digest()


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
        os.chdir("a/b")
        os.chdir("../..")
        assert os.getcwd() == f"{CAPIO_DIR}/tree"
        os.chdir(os.path.relpath("/usr"))
        assert os.getcwd() == "/usr"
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
        assert path.write_bytes(b"data") == 4 and path.read_bytes() == b"data"
        assert path.resolve() == path == (directory / "x" / ".." / "file").resolve()
        (directory / "touched").touch()
        (directory / "touched").touch()
        (directory / "touched").unlink()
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
            shutil.copytree(f"{CAPIO_DIR}/rmtree", f"{CAPIO_DIR}/copies")
            shutil.rmtree(f"{CAPIO_DIR}/rmtree")
            assert not os.access(f"{CAPIO_DIR}/rmtree", os.F_OK)
            shutil.copy2(outside, f"{CAPIO_DIR}/copies/copy2")
            shutil.move(f"{CAPIO_DIR}/copies/copy2", f"{outside}.moved")
            shutil.move(f"{outside}.moved", f"{CAPIO_DIR}/copies/moved")
            assert not os.path.exists(f"{outside}.moved")
            assert sorted(os.listdir(f"{CAPIO_DIR}/copies")) == ["moved", "nested"]
            assert os.path.getsize(f"{CAPIO_DIR}/copies/moved") == 500_000
            with open(f"{CAPIO_DIR}/copies/nested/file") as f:
                assert f.read() == "x"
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


def test_modules_imported_in_the_context(context):
    """shutil looks at the functions of os when it is imported."""
    @context
    def _():
        module = importlib.util.module_from_spec(importlib.util.find_spec("shutil"))
        module.__spec__.loader.exec_module(module)
        os.makedirs(f"{CAPIO_DIR}/late/nested")
        with open(f"{CAPIO_DIR}/late/nested/file", "w") as f:
            f.write("x")
        module.rmtree(f"{CAPIO_DIR}/late")
        assert not os.access(f"{CAPIO_DIR}/late", os.F_OK)
        assert subprocess.run(["true"]).returncode == 0  # looked up in PATH, with names in bytes


def test_numpy_text(context):
    numpy = pytest.importorskip("numpy")  # imported before the context, as most scripts do
    name = f"values_{os.getpid()}.txt"

    @context
    def _():
        numpy.savetxt(f"{CAPIO_DIR}/{name}", [1.0, 2.0])
        assert name in os.listdir(CAPIO_DIR)
        assert numpy.loadtxt(f"{CAPIO_DIR}/{name}").tolist() == [1.0, 2.0]
        numpy.savez(f"{CAPIO_DIR}/values.npz", x=[1, 2])
        with numpy.load(f"{CAPIO_DIR}/values.npz") as values:
            assert values["x"].tolist() == [1, 2]

    assert os.path.exists(f"{CAPIO_DIR}/{name}") == (VARIANT == "fs")


def test_outside_is_untouched(context):
    @context
    def _():
        with open(__file__) as f:
            assert isinstance(f, io.TextIOWrapper)
        assert os.stat(__file__).st_size > 0
