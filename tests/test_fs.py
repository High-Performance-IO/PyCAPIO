"""The file system variant. Run with CAPIO_VARIANT=fs."""
import errno
import os
import pathlib
import shutil
import subprocess
import sys

import pytest

from pycapio.internals import *
from utils import APP, CAPIO_DIR, WORKFLOW

ROOT = pathlib.Path(CAPIO_DIR)


def test_files_are_on_the_file_system(context):
    @context
    def _():
        assert pycapio_variant() == "fs"
        os.makedirs(ROOT / "a/b")
        os.makedirs(ROOT / "a/b", exist_ok=True)
        with open(ROOT / "a/b/file", "w") as f:
            f.write("written")
            f.flush()
            os.fsync(f.fileno())
        with open(ROOT / "a/b/file", "a") as f:
            f.write(" and appended")
        assert sorted(entry.name for entry in os.scandir(ROOT / "a")) == ["b"]

    # after the context: Python's own functions
    assert (ROOT / "a/b/file").read_text() == "written and appended"


def test_calls_that_the_kernel_runs(context):
    """What the memory variant does not implement works on real files."""

    @context
    def _():
        path = str(ROOT / "kernel")
        fd = os.open(path, os.O_CREAT | os.O_RDWR, 0o600)
        assert pycapio_is_capio_fd(fd)
        os.write(fd, b"0123456789")
        assert os.pread(fd, 3, 2) == b"234"
        buffer = bytearray(4)
        assert os.preadv(fd, [buffer], 6) == 4 and buffer == b"6789"
        if sys.platform == "darwin":
            with pytest.raises(OSError) as error:
                pycapio_sync_file_range(fd, 0, 10, 0)
            assert error.value.errno == errno.ENOSYS
            copy = os.open(ROOT / "sent", os.O_CREAT | os.O_WRONLY)
            with pytest.raises(OSError) as error:
                os.sendfile(copy, fd, 0, 10)
            assert error.value.errno == errno.ENOSYS
            os.close(copy)
        else:
            pycapio_sync_file_range(fd, 0, 10, 0)
            copy = os.open(ROOT / "sent", os.O_CREAT | os.O_WRONLY)
            assert os.sendfile(copy, fd, 0, 10) == 10
            os.close(copy)
            assert os.path.getsize(ROOT / "sent") == 10
        with pytest.raises(OSError) as error:
            pycapio_getxattr(path, "user.missing")
        assert error.value.errno in (errno.ENODATA, errno.ENOTSUP, getattr(errno, "ENOATTR", None))
        duplicate = os.dup(fd)
        assert pycapio_is_capio_fd(duplicate)
        os.close(fd)
        assert os.lseek(duplicate, 0, os.SEEK_END) == 10
        os.close(duplicate)


def test_rename_across_the_boundary(context, tmp_path):
    outside = tmp_path / "outside"
    outside.write_text("moved")

    @context
    def _():
        os.rename(outside, ROOT / "inside")
        assert not outside.exists()
        with open(ROOT / "inside") as f:
            assert f.read() == "moved"
        shutil.move(ROOT / "inside", outside)

    assert outside.read_text() == "moved"
    assert not (ROOT / "inside").exists()


def test_existing_files_and_links(context):
    (ROOT / "data").mkdir()
    (ROOT / "data/input").write_text("from before CAPIO")
    (ROOT / "link").symlink_to("data")

    @context
    def _():
        with open(ROOT / "data/input") as f:
            assert f.read() == "from before CAPIO"
        assert os.path.islink(ROOT / "link")
        assert os.path.realpath(ROOT / "link/input") == str(ROOT / "data/input")
        links = [entry.name for entry in os.scandir(ROOT) if entry.is_symlink()]
        assert links == ["link"]
        os.chdir(ROOT / "data")
        try:
            assert os.getcwd() == str(ROOT / "data")
            assert os.listdir() == ["input"]
            assert os.path.exists("input")
        finally:
            os.chdir("/")
        os.remove(ROOT / "link")
        shutil.rmtree(ROOT / "data")

    assert not (ROOT / "data").exists()


def test_errors(context):
    @context
    def _():
        with pytest.raises(FileNotFoundError):
            open(ROOT / "missing/file", "w")
        with pytest.raises(FileNotFoundError):
            os.stat(ROOT / "missing")
        os.mkdir(ROOT / "full")
        with open(ROOT / "full/file", "x"):
            pass
        with pytest.raises(FileExistsError):
            open(ROOT / "full/file", "x")
        with pytest.raises(OSError) as error:
            os.rmdir(ROOT / "full")
        assert error.value.errno == errno.ENOTEMPTY


def test_variant_is_checked(capio):
    with pytest.raises(PyCAPIOException, match="uses the fs variant.*CAPIO_VARIANT=memory"):
        pycapio_init(CAPIO_DIR=capio, CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME=APP,
                     variant="memory")
    with pytest.raises(PyCAPIOException, match="Unknown CAPIO variant"):
        pycapio_init(variant="disk")
    pycapio_init(CAPIO_DIR=capio, CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME=APP, variant="fs")


def test_context_checks_the_variant():
    from pycapio import CapioContext
    with pytest.raises(PyCAPIOException, match="uses the fs variant"):
        CapioContext(capio_dir=CAPIO_DIR, variant="memory")(lambda: None)()


def test_unknown_variant_is_not_imported():
    result = subprocess.run([sys.executable, "-c", "import pycapio"],
                            env=os.environ | {"CAPIO_VARIANT": "disk"},
                            capture_output=True, text=True, timeout=20)
    assert result.returncode == 1
    assert "CAPIO_VARIANT='disk' is not a variant of CAPIO" in result.stderr


def test_directory_must_exist(tmp_path):
    result = subprocess.run(
        [sys.executable, "-c", "import sys; from pycapio.internals import *;"
         "pycapio_init(sys.argv[1], 'app', sys.argv[2], variant='fs')",
         str(tmp_path / "missing"), f"{WORKFLOW}_missing"],
        env=os.environ | {"CAPIO_VARIANT": "fs"}, capture_output=True, text=True, timeout=20)
    assert result.returncode == 1
    assert "is not a directory" in result.stderr
