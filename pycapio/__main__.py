"""Command-line entry point for PyCAPIO.

This module  wraps an arbitrary Python script or module in a
:func:`pycapio.CapioContext` so that *every* I/O operation performed by that
program is transparently intercepted by CAPIO. No edits to the target program
are required.

Usage:
    .. code-block:: console

        pycapio --capio-dir ./dir --app-name app \\
            --workflow-name my_workflow my_step.py [script args...]
"""

import argparse
import importlib.util
import os
import runpy
import stat
import sys

from pycapio import (CAPIO_DEFAULT_APP_NAME, CAPIO_DEFAULT_WORKFLOW_NAME, CapioContext, _BUILTIN_STACK,
                     pycapio_variant)


def _on_disk(check, *path):
    """Whether a path on the file system passes ``check``, from :mod:`stat`.

    Python reads the code from there, also in the CAPIO directory.
    """
    try:
        return check(_BUILTIN_STACK["os.stat"](os.path.join(*path)).st_mode)
    except (OSError, ValueError):
        return False


def _run(target):
    """Run a script, a directory or an importable module as ``__main__``, once.

    Its exceptions, also :class:`SystemExit`, are left to Python, which prints the traceback.
    """
    name = target.rstrip("/")
    if _on_disk(stat.S_ISDIR, target):
        package = name.isidentifier() and _on_disk(stat.S_ISREG, target, "__init__.py")
        for entry in ("__main__.py", "main.py"):
            script = os.path.join(target, entry)
            if _on_disk(stat.S_ISREG, script):
                sys.path.insert(0, os.path.abspath(target))
                if package and entry == "__main__.py":  # it may have relative imports
                    sys.path.insert(1, os.path.abspath(os.path.dirname(name)))
                    return runpy.run_module(name, run_name="__main__", alter_sys=True)
                return runpy.run_path(script, run_name="__main__")
    elif _on_disk(stat.S_ISREG, target):
        script_dir = os.path.abspath(os.path.dirname(target))
        if script_dir not in sys.path:
            sys.path.insert(0, script_dir)
        return runpy.run_path(target, run_name="__main__")

    if os.getcwd() not in sys.path:
        sys.path.insert(0, os.getcwd())
    try:
        found = importlib.util.find_spec(target) is not None
    except (ImportError, ValueError):  # a parent package is missing, or this is not a name
        found = False
    if not found:
        sys.exit(f"[[PyCAPIO]] {target} is not a file, nor a module that Python can import")
    return runpy.run_module(target, run_name="__main__", alter_sys=True)


def main():
    """Parse CLI arguments and run the target script under CAPIO interception.

    The launcher accepts the following command-line arguments:

    ``--capio-dir``
        CAPIO directory to manage (default ``"."``).
    ``--workflow-name``
        CAPIO workflow name (default :data:`CAPIO_DEFAULT_WORKFLOW_NAME`).
    ``--app-name``
        CAPIO application name (default :data:`CAPIO_DEFAULT_APP_NAME`).
    ``--capio-cl``
        Path to a CAPIO-CL configuration file (default ``""``).
    ``--variant``
        Where the files of the CAPIO directory are: ``memory`` or ``fs``, on the
        file system. All the steps of a workflow use the same. By default the
        one of ``CAPIO_VARIANT``, else ``memory``: the launcher sets it, and
        starts again, when it asks for the other one.
    ``script_path``
        Path to the Python script, package directory, or importable module to
        execute.
    ``script_args``
        Remaining arguments forwarded verbatim to the target program via
        ``sys.argv``.--

    The target is launched inside a :func:`pycapio.CapioContext`: as a file, or a
    directory that has ``__main__.py`` or ``main.py``, if there is one of that
    name, and as an importable module otherwise. The exit code and the
    traceback are those of the target.
    """
    parser = argparse.ArgumentParser(description="PyCAPIO module launcher")
    parser.add_argument("--capio-dir", help="CAPIO directory", default=".")
    parser.add_argument("--workflow-name", help="CAPIO workflow name", default=CAPIO_DEFAULT_WORKFLOW_NAME)
    parser.add_argument("--app-name", help="CAPIO app name", default=CAPIO_DEFAULT_APP_NAME)
    parser.add_argument("--capio-cl", help="CAPIO-CL config file path", default="")
    parser.add_argument("--variant", choices=("memory", "fs"),
                        help="Keep CAPIO files in memory, or on the file system (default: "
                             "CAPIO_VARIANT, else memory)")
    parser.add_argument("script_path", help="Path to the Python module / script to run")
    parser.add_argument("script_args", nargs=argparse.REMAINDER, help="Args for the script")

    args = parser.parse_args()
    if args.variant is not None and args.variant != pycapio_variant():
        # The variant is chosen when pycapio is imported, which has happened: start again with it
        os.environ["CAPIO_VARIANT"] = args.variant
        os.execv(sys.executable, [sys.executable, "-m", "pycapio", *sys.argv[1:]])

    @CapioContext(capio_dir=args.capio_dir, workflow_name=args.workflow_name, app_name=args.app_name,
                  teardown_server=True, capio_cl_configuration_file=args.capio_cl)
    def _pycapio_launcher():
        """Resolve and execute the user-provided target inside the context."""
        # Update sys.argv so the target script sees its own arguments
        target = args.script_path
        sys.argv = [target] + args.script_args

        print(f"[[PyCAPIO]] CAPIO_DIR={args.capio_dir}")
        print(f"[[PyCAPIO]] CAPIO_APP_NAME={args.app_name}")
        print(f"[[PyCAPIO]] CAPIO_WORKFLOW_NAME={args.workflow_name}")
        print(f"[[PyCAPIO]] Launching \"{' '.join(sys.argv)}\"")

        _run(target)

    _pycapio_launcher()


if __name__ == "__main__":
    main()
