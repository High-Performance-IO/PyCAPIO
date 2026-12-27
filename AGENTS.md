# Writing code for PyCAPIO with an AI agent

These are the choices of the maintainers on how code is written in PyCAPIO. An agent follows them
when it writes or changes code. The file is a work in progress: it grows as more choices are made.
PyCAPIO builds on [CAPIO](https://github.com/High-Performance-IO/capio), whose `AGENTS.md` holds
the rules of the code of CAPIO that PyCAPIO compiles.

## Layout and build

- `pycapio/` is the Python package: `__init__.py` has `CapioContext` and the proxies that replace
  the built-in I/O functions, `__main__.py` the `pycapio` launcher, and `internals/` re-exports the
  native functions. `src/` and `include/` are the native module, `tests/` the pytest suite.
- In the native module, `libcapio.cpp` starts and stops the client and the server and has the
  `libcapio_*` functions, `PosixBindings.cpp` the `pycapio_*` bindings of the system calls,
  `pycapio.cpp` the module, `client/CapioClient.cpp` the CAPIO client of the process, and
  `Platform.cpp` what differs between Linux and macOS in PyCAPIO's own code: the server, the fields
  of `os` that only one system has, and the calls of Linux that CAPIO's `Kernel` does not have.
- The package is built by scikit-build-core with CMake, which fetches CAPIO and pybind11.
  CAPIO is pinned to a commit by `CAPIO_RELEASE_TAG` in `CMakeLists.txt`, and only there:
  `pyproject.toml` passes no tag, which would override it. The commit must exist on the CAPIO
  repository.
- The module is built in two variants from the same sources, as CAPIO builds its client:
  `_pycapio_memory` (`CAPIO_MEM_STREAM=1`) and `_pycapio_fs` (`0`). Each one links the classes of
  CAPIO's posix component (`capio/posix/src`), not `libcapio_posix.cpp`, which intercepts system
  calls. `pycapio` imports the one that `CAPIO_VARIANT` names (`memory` by default, or `fs`), and a
  process uses only one. The `variant` argument of `CapioContext` and `pycapio_init` only checks it,
  and the launcher's `--variant` sets `CAPIO_VARIANT` and starts again. A change is checked in both
  variants.
- PyCAPIO uses C++17. Its own sources build with `-Wall -Wextra -Wpedantic`, which CAPIO's do not.
- The supported Python releases are one list in `.github/workflows/ci_cd.yml`
  (`&python-versions`), which the Linux and macOS jobs share. A release is added or dropped there,
  in `CIBW_BUILD` of `.github/workflows/release.yml`, and in `requires-python` of `pyproject.toml`.

## Calls through CAPIO

- **Only the `libcapio_*` functions of `include/libcapio.hpp` call CAPIO's handlers, directly.**
  There is one for each system call, with the arguments of its namesake in libc: it calls the class
  of CAPIO (`CapioRead::read`, `CapioOpen::openAt`, ...) with the arguments that CAPIO's syscall
  adapter would give it, and, when the handler returns `CAPIO_TO_KERNEL`, makes the call itself.
  No table of function pointers, no system call numbers and no dispatch class stands between them:
  an agent does not add one.
- A `libcapio_*` function holds the rules that PyCAPIO adds to its call because it intercepts
  nothing: the resolution of a path of CAPIO (`libcapio_resolve()`, as CAPIO finds the current
  directory and the path of a directory descriptor with system calls that it expects to
  intercept), the offset of `O_APPEND`, `EXDEV` for a rename across the files in memory, and so on.
  A rule goes there, never in a caller.
- `run(handler, kernel)` in `libcapio.cpp` runs a call: `kernel` makes it with the member of
  CAPIO's `Kernel` of that call when there is one, otherwise with libc, or with the member of
  `Platform` for a call of Linux, through `libc()`, which turns -1 and `errno` into the negated
  `errno` that `Kernel` returns. Each `libcapio_*` function returns the result or the negated
  `errno`.
- The bindings (`PosixBindings.cpp`) and the classes of the module (`IOWrapper`,
  `ScandirIteratorWrapper`, `OsPath`) call only `libcapio_*`, and keep what is Python's: the GIL,
  released around a call that may wait for the server or another process, the buffers, the objects
  of `os`, and the `OSError`, with the path as the caller gave it. They include no header of CAPIO.
- PyCAPIO's own code makes no Linux system call by its number, and no `syscall_no_intercept`. The
  only use of libc's `syscall()` is in `Platform::getdents64`, which glibc 2.28, which the wheels
  are built with, does not wrap.
- `capio_client::enter()` does what CAPIO's hook does around a call: it makes the client of the
  process the one of the thread, settles a forked child, and holds the lock that the threads share.

## macOS

- CAPIO's posix component is written for Linux, and makes its calls to the kernel through its class
  `Kernel`. On macOS, PyCAPIO compiles `src/interface/macos.cpp`, which implements `Kernel` with
  libc, in place of CAPIO's `src/kernel.cpp`. Every file is compiled with
  `include/interface/macos.hpp` included first, which gives the names of Linux that macOS lacks, and
  `include/interface/macos/` stands in for the Linux headers that CAPIO includes.
- A call that CAPIO adds to `Kernel` gets its member in `src/interface/macos.cpp`. No Linux system
  call is translated: `macos.hpp` has only the `SYS_*` numbers that CAPIO compares with, and the
  `syscall_no_intercept` of `include/compat` answers only `SYS_gettid`, which the code that CAPIO
  shares with its server calls.
- A difference between Linux and macOS in PyCAPIO's own code goes in `Platform`: other code has no
  `#ifdef __APPLE__`.

## Comments and documentation

- All new code is documented with Doxygen, and so is code that is moved or changed: every class and
  function says what it is for, with `@param`, `@return` and, when it can throw, `@throws`. The CI
  job `comments` checks them with the settings of capio-tools.
- A comment is short and factual: what the code does or why. It is made of plain sentences that a
  reader who does not know the change can follow, and it never describes an older version.
- The documentation is in [capio-tools](https://github.com/High-Performance-IO/capio-tools)
  (`manual/pycapio`). A pull request that changes `include/`, `src/` or `pycapio/` links the pull
  request of capio-tools that documents it (`High-Performance-IO/capio-tools#N`), or has the label
  `no-docs`: the workflow `Documentation` checks it.
- Before every push, the changed C++ files are formatted with `clang-format -i` and the
  `.clang-format` of the repository.

## Tests

- The tests are run twice, as CI does: once with the default variant, once with `CAPIO_VARIANT=fs`,
  where `conftest.py` collects only `test_fs.py` and the tests that both variants share. They need
  `capio_server` on `PATH`: the one that the package installs is in the `bin` of its environment.
- A test that starts another Python process for a given variant sets `CAPIO_VARIANT` in its
  environment: the variant is chosen when `pycapio` is imported.
- A test that leaves a server or its shared memory behind breaks the next ones of the same
  workflow: each test uses its own workflow, derived from `WORKFLOW` of `tests/utils.py`.

## Pull request descriptions

- The title is one line with no final period. The first line of the description holds the issue
  links (`Closes #N. Part of #M.`), when there are any. Then comes a paragraph on what changes and
  why.
- The text is prose: short, plain sentences that a maintainer reads in a minute. No tables, no
  emoji, no list that repeats the diff. There is no `Tests` section: the checks show what CI runs.
- It says whether the behaviour changes, and if it does, how a user is affected.
- It says what is not done and left for a follow-up, and it is edited when the pull request
  changes.

## Pull requests and commits

- **Every pull request keeps this file up to date.** When a change makes something written here
  false or incomplete, the same pull request edits `AGENTS.md`.
- One subject for each pull request. A follow-up to the work of an open pull request goes in that
  pull request; an agent asks before it opens another one.
- An agent never: commits scratch files (notes, logs, build directories such as
  `cmake-build-debug/`), commits secrets, force-pushes or rewrites a branch that others use, merges a
  pull request, or skips CI or the hooks.
- An agent commits and pushes to the branch of the pull request after each change, without asking.
- Commit messages have a short one-line summary, and no `Co-Authored-By` line and no "Generated
  with" footer.
- For a small change, an agent builds and pushes, and watches the GitHub checks, which are the only
  ones on macOS. For a significant change (a new class, a moved subsystem, a change of behaviour) it
  also runs both variants of the tests locally before it pushes.
- CI runs for the pull requests whose base is `main`, and a push cancels the run in progress on the
  same branch: related commits are pushed together.
