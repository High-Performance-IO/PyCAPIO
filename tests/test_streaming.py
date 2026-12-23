"""A producer and a consumer in separate processes, with a CAPIO-CL configuration."""
import json
import os
import pathlib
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


def launch(tmp_path, name, *arguments, **kwargs):
    return subprocess.run(
        [sys.executable, "-m", "pycapio", "--capio-dir", "capio_dir", "--workflow-name",
         f"{WORKFLOW}_{name}", *arguments], cwd=tmp_path, capture_output=True, text=True, timeout=30,
        **kwargs)


def test_launcher_runs_a_failing_script_once(tmp_path):
    (tmp_path / "step.py").write_text("print('the script ran')\nraise RuntimeError('of the script')\n")
    result = launch(tmp_path, "failing", "step.py")
    assert result.returncode == 1
    assert result.stdout.count("the script ran") == 1
    assert 'step.py", line 2' in result.stderr and "RuntimeError: of the script" in result.stderr

    (tmp_path / "step.py").write_text("import sys\nsys.exit(int(sys.argv[1]))\n")
    for code in (0, 3):
        assert launch(tmp_path, "failing", "step.py", str(code)).returncode == code


def test_launcher_targets(tmp_path):
    package = tmp_path / "package"
    package.mkdir()
    (package / "__init__.py").touch()
    (package / "helper.py").write_text("value = 'helped'")
    (tmp_path / "directory").mkdir()
    (tmp_path / "directory" / "main.py").write_text("print('ran main')")
    (tmp_path / "module.py").write_text("print('ran module')")
    for code in ("from .helper import value", "from helper import value"):
        (package / "__main__.py").write_text(f"{code}\nprint('ran', value)")
        assert "ran helped" in launch(tmp_path, "targets", "package").stdout
    assert "ran main" in launch(tmp_path, "targets", "directory").stdout
    assert "ran module" in launch(tmp_path, "targets", "module").stdout
    # The CAPIO directory is also the one of the script, which is not a file of CAPIO
    assert "ran module" in launch(tmp_path, "targets", "--capio-dir", ".", "module.py").stdout
    result = launch(tmp_path, "targets", "missing.py")
    assert result.returncode == 1 and "missing.py is not a file" in result.stderr


@pytest.mark.parametrize("variant", ["memory", "fs"])
def test_server_outlives_the_step_that_started_it(tmp_path, variant):
    """The last step stops it."""
    workflow = f"{WORKFLOW}_last_{variant}"
    environment = os.environ | {"STREAM_DIR": str(tmp_path), "STREAM_WORKFLOW": workflow,
                                "STREAM_VARIANT": variant, "STREAM_FILE": "file"}
    script = HEADER.replace("teardown_server=False", "teardown_server=True") + """
@step(sys.argv[1])
def run():
    print("ready", flush=True)
    sys.stdin.readline()
    if sys.argv[1] == "second":
        with open(path, "w") as f:
            f.write("after the first one")
        with open(path) as f:
            print(f.read(), flush=True)
run()
"""
    steps = []
    try:
        for name in ("first", "second"):
            steps.append(subprocess.Popen([sys.executable, "-c", script, name], env=environment,
                                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
            assert next(lines(steps[-1])) == "ready"
        # Not communicate(), which waits for the server too: it writes to the output of the first
        steps[0].stdin.close()
        assert steps[0].wait(20) == 0
        assert os.path.exists(f"/dev/shm/{workflow}")
        steps[1].stdin.close()
        assert next(lines(steps[1])) == "after the first one"
        assert steps[1].wait(20) == 0
    finally:
        for step in steps:
            step.kill()
            step.wait()
            step.stdout.close()
    assert not os.path.exists(f"/dev/shm/{workflow}")
    assert not os.path.exists(f"/dev/shm/{workflow}_pycapio_clients")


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
        # The process that CAPIO ends cannot remove it. The next one of the workflow would
        pathlib.Path(f"/dev/shm/{workflow}_pycapio_clients").unlink(missing_ok=True)
    assert "joined" in results[0].stdout, results[0].stderr
    assert "joined" not in results[1].stdout
    assert results[1].returncode != 0
    assert "cannot be mixed" in results[1].stderr
