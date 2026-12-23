"""A producer and a consumer in separate processes, with a CAPIO-CL configuration."""
import json
import os
import subprocess
import sys
import textwrap

import pytest

from pycapio.internals import pycapio_init, pycapio_teardown
from utils import WORKFLOW

HEADER = """
import os, sys, time
from pycapio import CapioContext

def step(name):
    return CapioContext(capio_dir=os.environ["STREAM_DIR"], app_name=name,
                        workflow_name=os.environ["STREAM_WORKFLOW"], teardown_server=False,
                        variant=os.environ["STREAM_VARIANT"])

path = os.path.join(os.environ["STREAM_DIR"], os.environ["STREAM_FILE"])
FIRST = 256 * 1024  # a line of the cache of CAPIO: a reader is sent no less, before the commit
"""

PRODUCER = HEADER + """
@step("producer")
def produce():
    with open(path, "wb") as f:
        f.write(b"a" * FIRST)
        f.flush()
        print("first", flush=True)
        sys.stdin.readline()  # the test lets it finish
        f.write(b"b" * 1_000_000)
produce()
"""

CONSUMER = HEADER + """
@step("consumer")
def consume():
    with open(path, "rb") as f:
        print("opened", flush=True)
        first = f.read(FIRST)
        assert first == b"a" * FIRST
        print("first", flush=True)
        rest = f.read()
        assert rest == b"b" * 1_000_000, len(rest)
        print("done", flush=True)
consume()
"""


def lines(process):
    """The next line that the script printed, without those of CAPIO"""
    for line in process.stdout:
        if not line.startswith("["):
            yield line.strip()


@pytest.mark.parametrize("variant", ["memory", "fs"])
@pytest.mark.parametrize("fire", ["update", "no_update"])
def test_producer_consumer(tmp_path, fire, variant):
    workflow = f"{WORKFLOW}_{variant}_{fire}"
    # The servers of all workflows share their commits by multicast, without the name of the
    # workflow: a name that another run of the tests uses too would be committed by it
    name = f"{workflow}.dat"
    config = tmp_path / "capio_cl.json"
    config.write_text(json.dumps({
        "name": workflow,
        "IO_Graph": [
            {"name": "producer", "input_stream": [], "output_stream": [name],
             "streaming": [{"name": [name], "committed": "on_close", "mode": fire}]},
            {"name": "consumer", "input_stream": [name], "output_stream": []},
        ]}))
    directory = tmp_path / "capio_dir"
    directory.mkdir()

    environment = os.environ | {"CAPIO_WORKFLOW_NAME": workflow}
    server = subprocess.Popen(
        ["capio_server", "-o", f"capiocl.config_path={config}", "-o",
         "capio.backend.selected=none"], env=environment, stdout=subprocess.DEVNULL)
    environment |= {"STREAM_DIR": str(directory), "STREAM_WORKFLOW": workflow,
                    "STREAM_FILE": name,
                    "STREAM_VARIANT": variant}
    processes = []

    def run(script):
        process = subprocess.Popen([sys.executable, "-c", textwrap.dedent(script)], text=True,
                                   env=environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        processes.append(process)
        return process, lines(process)

    try:
        wait_for_server(workflow)
        consumer, consumed = run(CONSUMER)  # it waits for the producer to create the file
        producer, produced = run(PRODUCER)
        assert next(produced) == "first"
        assert next(consumed) == "opened"
        if fire == "no_update":  # the data is available before the file is complete
            assert next(consumed) == "first"
        producer.stdin.write("\n")
        producer.stdin.flush()
        if fire == "update":
            assert next(consumed) == "first"
        assert next(consumed) == "done"
        assert producer.wait(20) == 0
        assert consumer.wait(20) == 0
        if variant == "memory":
            assert not any(directory.iterdir())
        else:
            assert (directory / name).stat().st_size == 256 * 1024 + 1_000_000
    finally:
        for process in processes:
            process.kill()
            process.wait()
            process.stdin.close()
            process.stdout.close()
        server.terminate()
        server.wait(20)


def wait_for_server(workflow):
    import time
    deadline = time.monotonic() + 10
    while not os.path.exists(f"/dev/shm/{workflow}_request_buffer"):
        assert time.monotonic() < deadline
        time.sleep(0.01)


def test_server_starts_with_configuration(tmp_path):
    config = tmp_path / "capio_cl.json"
    config.write_text(json.dumps({"name": WORKFLOW, "IO_Graph": []}))
    pid = pycapio_init(CAPIO_DIR="/tmp", CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME="test",
                       capio_cl_configuration_file=str(config))
    with open(f"/proc/{pid}/cmdline") as f:
        assert f"capiocl.config_path={config}" in f.read()
    pycapio_teardown(True)
    assert not os.path.exists(f"/proc/{pid}")


def test_server_that_fails(tmp_path):
    from pycapio.internals import PyCAPIOException
    with pytest.raises(PyCAPIOException, match="exited while starting"):
        pycapio_init(CAPIO_DIR="/tmp", CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME="test",
                     capio_cl_configuration_file=str(tmp_path / "missing.json"))
    with pytest.raises(PyCAPIOException, match="locate"):
        pycapio_init(CAPIO_DIR="/tmp", CAPIO_WORKFLOW_NAME=WORKFLOW, CAPIO_APP_NAME="test",
                     capio_server_exec_path="no-such-server")


@pytest.mark.parametrize("variant", ["memory", "fs"])
def test_launcher(tmp_path, variant):
    (tmp_path / "step.py").write_text(textwrap.dedent("""
        import os, sys
        with open("capio_dir/file", "w") as f:
            f.write("streamed")
        with open("capio_dir/file") as f:
            print(f.read(), sys.argv[1:], os.listdir("capio_dir"))
    """))
    (tmp_path / "capio_dir").mkdir()
    result = subprocess.run(
        [sys.executable, "-m", "pycapio", "--capio-dir", "capio_dir", "--workflow-name",
         f"{WORKFLOW}_launcher_{variant}", "--variant", variant, "step.py", "argument"], cwd=tmp_path, capture_output=True,
        text=True, timeout=30)
    assert result.returncode == 0, result.stderr
    assert "streamed ['argument'] ['file']" in result.stdout
    assert (tmp_path / "capio_dir" / "file").exists() == (variant == "fs")


def test_variants_cannot_be_mixed(tmp_path):
    """The server refuses the other variant, and CAPIO ends the process."""
    workflow = f"{WORKFLOW}_mixed"
    server = subprocess.Popen(["capio_server", "-o", "capio.backend.selected=none"],
                              env=os.environ | {"CAPIO_WORKFLOW_NAME": workflow},
                              stdout=subprocess.DEVNULL)
    try:
        wait_for_server(workflow)
        results = [subprocess.run(
            [sys.executable, "-c", "import sys; from pycapio.internals import *;"
             "pycapio_init(sys.argv[1], 'app', sys.argv[2], variant=sys.argv[3]); print('joined')",
             str(tmp_path), workflow, variant], capture_output=True, text=True, timeout=20)
            for variant in ("fs", "memory")]
    finally:
        server.terminate()
        server.wait(20)
    assert "joined" in results[0].stdout, results[0].stderr
    assert "joined" not in results[1].stdout
    assert results[1].returncode != 0
    assert "cannot be mixed" in results[1].stderr
