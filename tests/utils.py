import atexit
import os
import shutil
import socket
import sys
import tempfile
from pathlib import Path

import _posixshmem
import psutil

# Names used by the test suite. CAPIO reads them once for each process, so all the tests share them.
# The workflow is of this process only: other ones, also of another run of the tests on the same
# machine, do not affect the tests, which inspect only the shared memory of their own.
WORKFLOW = f"pycapio_test_{os.getpid()}"
APP = "test"

# The CAPIO variant of this run of the tests, which pycapio imports: a process can use only one. With
# "fs", only the tests of tests/test_fs.py and the ones that both variants share are run (see
# conftest.py).
VARIANT = os.environ.get("CAPIO_VARIANT", "memory")
if VARIANT == "memory":
    CAPIO_DIR = os.path.realpath("/tmp")  # a link on macOS
else:
    CAPIO_DIR = os.path.realpath(tempfile.mkdtemp(prefix="pycapio_test_"))
    atexit.register(shutil.rmtree, CAPIO_DIR, ignore_errors=True)


def _is_test_workflow_segment(name: str) -> bool:
    name = name.removeprefix("sem.")
    return name == WORKFLOW or name.startswith(WORKFLOW + "_")


def check_shm_cleaned():
    if not Path("/dev/shm").is_dir():  # macOS cannot list its shared memory
        return True

    for file_path in Path("/dev/shm").iterdir():
        if not file_path.is_file() or not _is_test_workflow_segment(file_path.name):
            continue
        try:
            if "CAPIO" in file_path.read_text(errors='ignore'):
                return False
        except (PermissionError, FileNotFoundError):
            continue

    return True


def server_ready(workflow):
    """Whether the server of a workflow has made the queue of the requests, which it makes last."""
    return shm_exists(f"{workflow}_request_buffer")


def shm_exists(name):
    """Whether CAPIO has a shared memory object of this name."""
    if sys.platform != "darwin":
        return os.path.exists(f"/dev/shm/{name}")
    kernel_name = f"/{name}"
    if len(kernel_name) > 30:  # as PosixIpc::name of CAPIO
        value = 14695981039346656037
        for byte in name.encode():
            value = ((value ^ byte) * 1099511628211) % 2**64
        kernel_name = f"/capio_{value:016x}"
    try:
        os.close(_posixshmem.shm_open(kernel_name, os.O_RDONLY, mode=0))
    except FileNotFoundError:
        return False
    return True


def clients_file(workflow):
    """The file that the PyCAPIO processes of a workflow lock."""
    darwin_user_temp_dir = 65537  # a name that Python does not have
    directory = os.confstr(darwin_user_temp_dir) if sys.platform == "darwin" else "/dev/shm"
    return Path(directory, f"{workflow}_pycapio_clients")


def _is_capio_proc(proc):
    try:
        if "capio_server" in proc.name().lower():
            return True
        return any("capio_server" in part.lower() for part in proc.cmdline())
    except (psutil.NoSuchProcess, psutil.AccessDenied, psutil.ZombieProcess):
        return False


def capio_servers():
    """Return the live capio_server processes started by this test process.

    PyCAPIO forks the server from the process calling pycapio_init, so the servers booted by the
    tests are descendants of the test process. Servers belonging to other users, sessions or
    workflows on the same machine are ignored, and are never terminated by the cleanup helpers.
    Zombies (servers that already exited but were not reaped yet) are not running.
    """
    servers = []
    for proc in psutil.Process().children(recursive=True):
        try:
            if proc.status() == psutil.STATUS_ZOMBIE:
                continue
        except psutil.NoSuchProcess:
            continue
        if _is_capio_proc(proc):
            servers.append(proc)
    return servers


def is_capio_running():
    return len(capio_servers()) > 0


def terminate_capio_servers(timeout=None):
    procs_to_kill = []
    for proc in capio_servers():
        try:
            proc.terminate()
            procs_to_kill.append(proc)
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            continue
    # wait_procs also reaps the servers, which are children of this process
    psutil.wait_procs(procs_to_kill, timeout=timeout)
    return procs_to_kill


def kill_capio_server():
    terminate_capio_servers()

    registry = f"files_location_{socket.gethostname()}.txt"
    if os.path.exists(registry):  # guard: original crashed when absent
        os.remove(registry)

    assert check_shm_cleaned()
