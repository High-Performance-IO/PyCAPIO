import os

from pycapio import PyCapioPath
from pycapio.internals import FILE_MODES, pycapio_open

def test_basename():
    assert PyCapioPath.basename("/tmp/a/b.txt") == "b.txt"


def test_dirname():
    assert PyCapioPath.dirname("/tmp/a/b.txt") == "/tmp/a"


def test_join_basic():
    assert PyCapioPath.join("/tmp/a", "b.txt") == "/tmp/a/b.txt"


def test_join_empty_operands():
    assert PyCapioPath.join("", "") == ""
    assert PyCapioPath.join("", "b") == "b"
    assert PyCapioPath.join("a", "") == "a/"


def test_splitext():
    assert PyCapioPath.splitext("/tmp/a/b.txt") == ("/tmp/a/b", ".txt")
    assert PyCapioPath.splitext("/tmp/a/noext") == ("/tmp/a/noext", "")


def test_same_as_python():
    names = ("", ".", "/", "a", "a/", "a//b/../c.tar.gz", "/tmp/a/b.txt", "../x", ".hidden", "/usr/bin")
    for name in names + tuple(map(os.fsencode, names)):
        for function in ("basename", "dirname", "split", "splitext", "normpath", "abspath", "isabs",
                         "realpath", "exists", "isdir"):
            assert getattr(PyCapioPath, function)(name) == getattr(os.path, function)(name), \
                (function, name)
        assert PyCapioPath.join(name, name[:0], name) == os.path.join(name, name[:0], name)
        if name:
            assert PyCapioPath.relpath(name) == os.path.relpath(name)
            assert PyCapioPath.relpath(name, name) == os.path.relpath(name, name)
    assert PyCapioPath.realpath("/usr/bin", strict=True) == os.path.realpath("/usr/bin")


def test_isabs():
    assert PyCapioPath.isabs("/tmp/a") is True
    assert PyCapioPath.isabs("a/b") is False


def test_normpath_collapses_dotdot():
    assert PyCapioPath.normpath("/tmp/a/../b") == "/tmp/b"


def test_abspath():
    for path in ("", ".", "a/../b", "/tmp/a/", "/", "x/"):
        assert PyCapioPath.abspath(path) == os.path.abspath(path)


def test_split_into_head_and_tail():
    assert PyCapioPath.split("/tmp/a/b.txt") == ("/tmp/a", "b.txt")


def test_normcase_is_identity_on_unix():
    assert PyCapioPath.normcase("/Tmp/MixedCase") == "/Tmp/MixedCase"


def test_relpath():
    assert PyCapioPath.relpath("/tmp/a/b", "/tmp") == "a/b"


def test_exists_and_isfile_for_written_file(capio):
    path = f"{capio}/ospath_file.dat"

    fd = pycapio_open(path, FILE_MODES["O_CREAT"] | FILE_MODES["O_WRONLY"], 0o777)
    assert fd != -1
    from pycapio.internals import PyCapioTextIOWrapper

    wrapper = PyCapioTextIOWrapper(fd)
    wrapper.write("some content")
    del wrapper  # flush + close

    assert PyCapioPath.exists(path) is True
    assert PyCapioPath.isfile(path) is True
    # the file is purely virtual: it never hits the real filesystem
    assert not os.path.exists(path)
