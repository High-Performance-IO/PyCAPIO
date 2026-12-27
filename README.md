<img src="https://raw.githubusercontent.com/High-Performance-IO/PyCAPIO/main/media/pycapio-logo.svg" alt="PyCAPIO logo" width="160">

# PyCAPIO

[![CI Tests](https://img.shields.io/github/actions/workflow/status/High-Performance-IO/PyCAPIO/ci_cd.yml?logo=githubactions&label=CI%20Tests)](https://github.com/High-Performance-IO/PyCAPIO/actions)
[![PyPI version](https://img.shields.io/pypi/v/pycapio.svg?logo=pypi)](https://pypi.org/project/pycapio/)
![Python](https://img.shields.io/badge/dynamic/regex?url=https%3A%2F%2Fraw.githubusercontent.com%2FHigh-Performance-IO%2FPyCAPIO%2Frefs%2Fheads%2Fmain%2Fpyproject.toml&search=requires-python%20%3D%20%22%28%5B%5E%22%5D%2B%29%22&replace=%241&label=Python&logo=python)

**PyCAPIO** brings transparent data streaming to file-based Python workflows, minimizing I/O bottlenecks without
requiring code modifications.
PyCAPIO works by monkey patching built-in IO methods and classes, interfacing them natively with the CAPIO methodology.

## Installation

PyCAPIO needs Python 3.11 or later.

```bash
pip install pycapio
```

There are prebuilt packages for Linux. On macOS, where PyCAPIO is experimental, `pip` builds it from source: that needs
Xcode's command line tools and CMake.

## Quick start

Run a whole workflow step through CAPIO:

```bash
pycapio --capio-dir ./dir --app-name app --workflow-name ./workflow my_step.py
```

Or only the I/O of one function:

```python
from pycapio import CapioContext


@CapioContext(capio_dir=".", app_name="reader", workflow_name="example_workflow")
def read(path):
    with open(path, "r") as f:
        return f.read()


data = read("example.txt")
```

The files of the CAPIO directory stay in the memory of the CAPIO server. With `CAPIO_VARIANT=fs` in the environment
of the process, or `--variant fs`, they are in the directory itself. The variant is chosen when `pycapio` is imported,
and a process uses only one: `variant=` in `CapioContext` checks that it is the expected one. All the applications of a
workflow must use the same variant.

> [!IMPORTANT]
> PyCAPIO intercepts the I/O that uses Python's built-in methods. For a script that relies on external libraries compiled
> into shared objects (`.so` files), use the `LD_PRELOAD` approach of CAPIO instead.

## Documentation

- [User guide](https://capio.hpc4ai.it/docs/pycapio/pycapio_user.html): installation, build from source, usage and the two variants
- [Developer guide](https://capio.hpc4ai.it/docs/pycapio/pycapio_developer.html): native layer and source code reference

The pages are in [capio-tools](https://github.com/High-Performance-IO/capio-tools/tree/master/manual/pycapio).

# Team

## Developing team

| Name                         | Role                    | Contact                                                                                                                        |
|------------------------------|-------------------------|--------------------------------------------------------------------------------------------------------------------------------|
| **Marco Edoardo Santimaria** | Designer and Maintainer | [email](mailto:marcoedoardo.santimaria@unito.it)  \| [Homepage](https://alpha.di.unito.it/marco-santimaria/)                   |
| **Rosa Filgueira**           | Workflows Expert        | [email](mailto:r.filgueira@ed.ac.uk)              \| [Homepage](https://www.epcc.ed.ac.uk/about-us/our-team/dr-rosa-filgueira) |
| **Iacopo Colonnelli**        | Workflows Expert        | [email](mailto:iacopo.colonnelli@unito.it)    \| [Homepage](https://alpha.di.unito.it/iacopo-colonnelli/)                      |
| **Marco Aldinucci**          | Supervisor              | [email](mailto:marco.aldinucci@unito.it)  \| [Homepage](https://alpha.di.unito.it/marco-aldinucci/)                            |
