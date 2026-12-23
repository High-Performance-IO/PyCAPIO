<img src="https://raw.githubusercontent.com/High-Performance-IO/PyCAPIO/main/media/pycapio-logo.svg" alt="PyCAPIO logo" width="160">

# PyCAPIO

[![CI Tests](https://img.shields.io/github/actions/workflow/status/High-Performance-IO/PyCAPIO/ci_cd.yml?logo=githubactions&label=CI%20Tests)](https://github.com/High-Performance-IO/PyCAPIO/actions)
[![PyPI version](https://img.shields.io/pypi/v/pycapio.svg?logo=pypi)](https://pypi.org/project/pycapio/)
![Python](https://img.shields.io/badge/dynamic/regex?url=https%3A%2F%2Fraw.githubusercontent.com%2FHigh-Performance-IO%2FPyCAPIO%2Frefs%2Fheads%2Fmain%2Fpyproject.toml&search=requires-python%20%3D%20%22%28%5B%5E%22%5D%2B%29%22&replace=%241&label=Python&logo=python)

**PyCAPIO** brings transparent data streaming to file-based Python workflows, minimizing I/O bottlenecks without
requiring code modifications.
PyCAPIO works by monkey patching built-in IO methods and classes, interfacing them natively with the CAPIO methodology.

---

## Prerequisites

Before installing PyCAPIO, ensure your system meets the following requirements:

| Dependency      | Minimum Version / Notes                              |
|:----------------|:-----------------------------------------------------|
| **Python**      | $\ge$ 3.10 (including development libraries/headers) |
| **MPI**         | Optional (e.g., OpenMPI, MPICH)                      |
| **Build Tools** | CMake & GCC compilers                                |

At Compile time, [CAPIO](https://github.com/High-Performance-IO/capio) is also fetched and compiled from source.

---

## Installation

### From PyPI (Recommended)

PyCAPIO is available as prebuilt wheels on PyPI. You can install it inside a virtual environment:

```bash
python3 -m venv venv
source venv/bin/activate
pip install pycapio
```

### From Source

To build and install PyCAPIO from the source repository:

```bash
git clone https://github.com/High-Performance-IO/PyCAPIO.git
cd PyCAPIO
python3 -m venv venv
source venv/bin/activate
pip install .
```

## Usage

1. Global Interception (CLI)
   PyCAPIO can be invoked via the command line to inject streaming capabilities across your entire workflow step:
    ```bash
   pycapio --capio-dir ./dir --app-name app --workflow-name ./workflow my_step.py
   ```
2. Fine-Grained Interception (CapioContext)
   For precise control over which regions handle interception, use the CapioContext decorator. Only I/O operations
   executed inside this context will be intercepted by CAPIO.
    ```python
    from pycapio import CapioContext
    
    
    @CapioContext(capio_dir=".", app_name="reader", workflow_name="example_workflow")
    def read(path):
        with open(path, "r") as f:
            data = f.read()
            return data
    
    # Only I/O within this function call is intercepted
    data = read("example.txt")
    ```
3. PyCAPIO internal
   It is finally possible to use PyCAPIO's internal methods to intercept I/O operations. To do this, simply import the
   PyCAPIO internal module and use its methods.
    ```python
   from pycapio.internals import *
   ```
   This will import all the necessary methods and classes that can be used to develop custom IO modules which will
   interface directly with the CAPIO server. There is a `pycapio_*` function for each system call that CAPIO handles
   (`pycapio_open`, `pycapio_read`, `pycapio_stat`, `pycapio_rename`, ...), with the arguments of its namesake in `os`.

# Important Notes

> [!IMPORTANT]
> PyCAPIO natively intercepts I/O operations that use Python's built-in methods. If your script relies on external libraries compiled into shared objects (.so files), please bypass Python-level interception and use the standard LD_PRELOAD approach for CAPIO instead.

## Where the files are

CAPIO has two variants, and PyCAPIO supports both:

| Variant            | Files of the CAPIO directory                                                                   |
|--------------------|------------------------------------------------------------------------------------------------|
| `memory` (default) | In the memory of the CAPIO server, never on disk.                                              |
| `fs`               | In the directory itself, which must exist. CAPIO makes the readers wait for the data they need. |

Choose with `CapioContext(variant="fs", ...)`, `pycapio --variant fs ...` or `pycapio_init(variant="fs", ...)`. All the
applications of a workflow must use the same variant: CAPIO ends a process that does not.

> [!NOTE]
> - The names in a CAPIO-CL configuration file start from `CAPIO_DIR`: `data.txt` and `/data.txt` are both
>   `CAPIO_DIR/data.txt`.
> - As with CAPIO itself, `open`, `os.stat` and `os.path.exists` on a file that does not exist yet wait until it is
>   created, unless the CAPIO-CL configuration names the application as a producer of the file.
> - With the `fs` variant, workflows that run at the same time on one network must not use the same file names in their CAPIO directories: CAPIO
>   shares the commits of files without the name of the workflow, so a reader may miss data without an error.
> - A process uses one CAPIO directory, workflow and application name. Its threads share one CAPIO client: while one of
>   them waits for data, the CAPIO calls of the others wait too. Use separate processes for a producer and a consumer.

# Team

## Developing team

| Name                         | Role                    | Contact                                                                                                                        |
|------------------------------|-------------------------|--------------------------------------------------------------------------------------------------------------------------------|
| **Marco Edoardo Santimaria** | Designer and Maintainer | [email](mailto:marcoedoardo.santimaria@unito.it)  \| [Homepage](https://alpha.di.unito.it/marco-santimaria/)                   |
| **Rosa Filgueira**           | Workflows Expert        | [email](mailto:r.filgueira@ed.ac.uk)              \| [Homepage](https://www.epcc.ed.ac.uk/about-us/our-team/dr-rosa-filgueira) |
| **Iacopo Colonnelli**        | Workflows Expert        | [email](mailto:iacopo.colonnelli@unito.it)    \| [Homepage](https://alpha.di.unito.it/iacopo-colonnelli/)                      |
| **Marco Aldinucci**          | Supervisor              | [email](mailto:marco.aldinucci@unito.it)  \| [Homepage](https://alpha.di.unito.it/marco-aldinucci/)                            |
