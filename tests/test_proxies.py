import os

import pytest

from pycapio.internals import *

CAPIO_DIR = "/tmp"

from pycapio import (
    mkdir_proxy,
    makedirs_proxy,
    scandir_proxy,
    open_proxy,
    listdir_proxy
)

from utils import *


def test_mkdir_proxy():
    assert not is_capio_running()
    pycapio_init(CAPIO_DIR=CAPIO_DIR, CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME=APP)
    assert is_capio_running()

    mkdir_proxy("./test_directory")
    assert os.path.exists("./test_directory")
    os.rmdir("./test_directory")

    mkdir_proxy(f"{CAPIO_DIR}/test_directory")
    assert not os.path.exists(f"{CAPIO_DIR}/test_directory")

    pycapio_teardown()
    kill_capio_server()
    assert not is_capio_running()


def test_makedirs_proxy():
    pycapio_init(CAPIO_DIR=CAPIO_DIR, CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME=APP)

    path = f"{CAPIO_DIR}/test_directory/test1/test2/test3"
    makedirs_proxy(path)
    assert PyCapioPath.isdir(path)
    assert PyCapioPath.isdir(f"{CAPIO_DIR}/test_directory/test1")
    assert not os.path.exists(f"{CAPIO_DIR}/test_directory")
    makedirs_proxy(path, exist_ok=True)
    with pytest.raises(FileExistsError):
        makedirs_proxy(path)


def test_dir_proxies():
    assert not is_capio_running()
    pycapio_init(CAPIO_DIR=CAPIO_DIR, CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME=APP)
    assert is_capio_running()

    FILES = [
        "file1",
        "file2",
        "file3",
        "file4",
    ]

    mkdir_proxy(f"{CAPIO_DIR}/test_directory")

    for file in FILES:
        wrapper = open_proxy(f"{CAPIO_DIR}/test_directory/{file}", "w")
        wrapper.write("".join(["a" for _ in range(1024)]))
        wrapper.close()

    assert listdir_proxy(f"{CAPIO_DIR}/test_directory") == FILES

    for file in scandir_proxy(f"{CAPIO_DIR}/test_directory"):
        assert file.name in FILES
        read_wrapper =open_proxy(f"{CAPIO_DIR}/test_directory/{file.name}")
        assert len(read_wrapper.read()) == 1024
        read_wrapper.close()

    pycapio_teardown()
    kill_capio_server()
    assert not is_capio_running()
