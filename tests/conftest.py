import json
import os
import socket

import pytest

from utils import APP, CAPIO_DIR, VARIANT, WORKFLOW, is_capio_running, terminate_capio_servers

collect_ignore_glob = ["test_fs.py"]
if VARIANT == "fs":
    shared = ("test_fs.py", "test_stdlib.py")
    collect_ignore_glob = [name for name in os.listdir(os.path.dirname(__file__))
                           if name.startswith("test_") and name not in shared]

# Exported by CapioServer::start only when unset: clear them between tests, otherwise the workflow
# and app names of a test leak into the following ones.
_CAPIO_ENV_VARS = ("CAPIO_DIR", "CAPIO_WORKFLOW_NAME", "CAPIO_APP_NAME")


def _remove_files_location():
    registry = f"files_location_{socket.gethostname()}.txt"
    if os.path.exists(registry):
        try:
            os.remove(registry)
        except OSError:
            pass


def force_cleanup():
    import atexit

    import pycapio
    from pycapio.internals import pycapio_teardown

    try:
        pycapio_teardown(True)
    except Exception:
        pass

    try:
        atexit.unregister(pycapio_teardown)
    except Exception:
        pass
    pycapio.py_capio_initialized = False

    terminate_capio_servers(timeout=10)
    _remove_files_location()

    for var in _CAPIO_ENV_VARS:
        os.environ.pop(var, None)
        os.unsetenv(var)  # CapioServer::start sets them without os.environ, which does not know them


@pytest.fixture
def capio():
    from pycapio.internals import pycapio_init

    assert not is_capio_running()
    pycapio_init(
        CAPIO_DIR=CAPIO_DIR,
        CAPIO_WORKFLOW_NAME=WORKFLOW,
        CAPIO_APP_NAME=APP,
        variant=VARIANT,
    )
    assert is_capio_running()

    try:
        yield CAPIO_DIR
    finally:
        force_cleanup()
        assert not is_capio_running()


@pytest.fixture
def context(tmp_path):
    """Run a function in a CapioContext, as the producer of all the files.

    To any other application, CAPIO answers a stat of a missing file only once it is created.
    """
    from pycapio import CapioContext

    config = tmp_path / "capio_cl.json"
    config.write_text(json.dumps({
        "name": WORKFLOW, "IO_Graph": [{"name": APP, "input_stream": [], "output_stream": ["*"]}]}))
    return lambda func: CapioContext(capio_dir=CAPIO_DIR, app_name=APP, workflow_name=WORKFLOW,
                                     capio_cl_configuration_file=str(config),
                                     variant=VARIANT)(func)()


@pytest.fixture(autouse=True)
def _ensure_clean_capio():
    yield
    force_cleanup()
