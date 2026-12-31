#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/stl/filesystem.h>
#include <sys/wait.h>

#pragma GCC visibility push(default)
#include <libcapio.hpp>
#pragma GCC visibility pop

#include "Errors.hpp"
#include "IOWrapper.hpp"
#include "OsPath.hpp"
#include "PosixBindings.hpp"
#include "ScandirIteratorWrapper.hpp"
#include "common/constants.hpp"
#include "common/platform.hpp"

namespace py11 = pybind11;
using namespace pybind11::literals;
using ReleaseGil = py11::call_guard<py11::gil_scoped_release>;

namespace {

constexpr int PYCAPIO_DEFAULT_SERVER_TIMEOUT = 10;
constexpr char PYCAPIO_MEMORY_VARIANT[]      = "memory";
constexpr char PYCAPIO_FS_VARIANT[]          = "fs";

std::string active_variant() {
    return CapioClient::isMemoryVariant() ? PYCAPIO_MEMORY_VARIANT : PYCAPIO_FS_VARIANT;
}

int init_capio(const std::filesystem::path &capio_dir, const std::string &app_name,
               const std::string &workflow_name, const std::string &server_exec_path,
               const std::string &capio_cl_config, const int await_server_timeout_seconds,
               const std::string &variant) {
    const std::string current = active_variant();
    if (!variant.empty() && variant != PYCAPIO_MEMORY_VARIANT && variant != PYCAPIO_FS_VARIANT) {
        throw PyCapioException("Unknown CAPIO variant '" + variant + "': use '" +
                               PYCAPIO_MEMORY_VARIANT + "' or '" + PYCAPIO_FS_VARIANT + "'");
    }
    if (!variant.empty() && variant != current) {
        throw PyCapioException("This process uses the " + current +
                               " variant of CAPIO: set CAPIO_VARIANT=" + variant +
                               " before PyCAPIO is imported to use the " + variant + " one");
    }

    CapioServer::Options options;
    options.capio_dir       = capio_dir;
    options.app_name        = app_name;
    options.workflow_name   = workflow_name;
    options.executable      = server_exec_path;
    options.config_path     = capio_cl_config;
    options.timeout_seconds = await_server_timeout_seconds;

    try {
        return static_cast<int>(CapioServer::start(options));
    } catch (const std::runtime_error &error) {
        throw PyCapioException(error.what());
    }
}

void teardown_capio(const bool teardown_server) {
    const pid_t server = teardown_server ? CapioServer::serverPid() : -1;
    CapioServer::stop(teardown_server);
    if (server > 0 && CapioServer::serverPid() == -1 &&
        Platform::processStartTime(server).empty()) {
        // The server's main thread has ended; wait for its remaining threads so waitpid reaps it
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            const pid_t reaped = ::waitpid(server, nullptr, WNOHANG);
            if (reaped == server || (reaped < 0 && errno == ECHILD)) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}

std::filesystem::path get_capio_dir() {
    if (!CapioClient::isConnected()) {
        throw PyCapioException("CAPIO is not initialized");
    }
    return CapioClient::capioDir();
}

std::string resolve_path(const std::filesystem::path &path, const int dir_fd) {
    return CapioClient::capioPath(path, dir_fd).value_or(path.native());
}

std::string fd_path(const int fd) {
    const auto path = CapioClient::fdPath(fd);
    if (!path) {
        throw CapioOsError(EBADF);
    }
    return *path;
}

template <IOMode Mode>
void register_IO_wrapper(py11::module_ &m, const char *name, uint64_t default_chunk) {
    using W = IOWrapper<Mode>;

    const auto wrap = [](const std::string &data) -> py11::object {
        if constexpr (Mode == IOMode::Text) {
            return py11::str(data);
        } else {
            return py11::bytes(data);
        }
    };
    const auto unlocked = [](auto call) {
        const py11::gil_scoped_release release;
        return call();
    };

    // The questions about a file, which one that is closed does not answer
    const auto ask = [](bool (*question)(const W &)) {
        return [question](const W &self) {
            if (self.closed()) {
                throw py11::value_error("I/O operation on closed file");
            }
            return question(self);
        };
    };

    // Python destroys the wrapper with the GIL, which its destructor does not release: a close
    // does not wait for other processes
    auto wrapper = py11::class_<W>(m, name, py11::dynamic_attr()); // open_proxy adds name and mode
    wrapper
        .def(py11::init<int, uint64_t>(), py11::arg("fd"), py11::arg("chunk_size") = default_chunk)
        .def(
            "read",
            [=](W &self, const std::optional<int64_t> size) {
                return wrap(unlocked([&] { return self.read(size.value_or(-1)); }));
            },
            py11::arg("size") = -1)
        .def("readline", [=](W &self) { return wrap(unlocked([&] { return self.readline(); })); })
        .def("readlines",
             [=](W &self) {
                 py11::list lines;
                 for (const auto &line : unlocked([&] { return self.readlines(); })) {
                     lines.append(wrap(line));
                 }
                 return lines;
             })
        .def(
            "write",
            [=](W &self, const py11::object &data) {
                if constexpr (Mode == IOMode::Text) {
                    const auto text = data.cast<py11::str>().cast<std::string>();
                    unlocked([&] { return self.write(text); });
                    return static_cast<int64_t>(py11::len(data)); // characters, as in Python
                } else if (py11::isinstance<py11::str>(data)) {
                    throw py11::type_error("a bytes-like object is required, not 'str'");
                } else {
                    // Anything with a buffer: bytes, bytearray, memoryview, arrays
                    Py_buffer view;
                    if (PyObject_GetBuffer(data.ptr(), &view, PyBUF_CONTIG_RO) != 0) {
                        throw py11::error_already_set();
                    }
                    const std::string bytes(static_cast<const char *>(view.buf), view.len);
                    PyBuffer_Release(&view);
                    return unlocked([&] { return self.write(bytes); });
                }
            },
            py11::arg("text"))
        .def("writelines", &W::writelines, py11::arg("lines"), ReleaseGil())
        .def("fileno", &W::fileno)
        .def("close", &W::close, ReleaseGil())
        .def("flush", &W::flush, ReleaseGil())
        .def("seek", &W::seek, py11::arg("offset") = 0, py11::arg("whence") = SEEK_SET,
             ReleaseGil())
        .def("tell", &W::tell, ReleaseGil())
        .def_property_readonly("closed", &W::closed)
        .def("readable", ask([](const W &self) { return self.readable(); }))
        .def("writable", ask([](const W &self) { return self.writable(); }))
        .def("seekable", ask([](const W &) { return true; }))
        .def("isatty", ask([](const W &) { return false; }))
        .def("__iter__", [](py11::object self) { return self; })
        .def("__next__",
             [=](W &self) {
                 const auto line = unlocked([&] { return self.readline(); });
                 if (line.empty()) {
                     throw py11::stop_iteration();
                 }
                 return wrap(line);
             })
        .def("__enter__", [](py11::object self) { return self; })
        .def("__exit__", [=](W &self, const py11::args &) { unlocked([&] { self.close(); }); });

    if constexpr (Mode == IOMode::Text) {
        wrapper.attr("encoding") = "utf-8";
        wrapper.attr("errors")   = "strict";
        wrapper.attr("newlines") = py11::none();
    } else {
        wrapper
            .def(
                "read1",
                [=](W &self, const int64_t size) {
                    const size_t wanted = size < 0 ? default_chunk : size;
                    return wrap(unlocked([&] { return self.read_available(wanted); }));
                },
                py11::arg("size") = -1)
            .def(
                "readinto",
                [=](W &self, const py11::buffer &buffer) {
                    const auto info = buffer.request(true);
                    const auto data =
                        unlocked([&] { return self.read(info.size * info.itemsize); });
                    std::copy(data.begin(), data.end(), static_cast<char *>(info.ptr));
                    return data.size();
                },
                py11::arg("buffer"));
    }
}

} // namespace

// Built once for each variant, as _pycapio_memory and _pycapio_fs: see CMakeLists.txt
PYBIND11_MODULE(PYCAPIO_MODULE_NAME, m) {

    m.doc() = "Python bindings for the CAPIO methodology";

    m.attr("FILE_MODES") =
        py11::dict("O_RDONLY"_a = O_RDONLY, "O_WRONLY"_a = O_WRONLY, "O_RDWR"_a = O_RDWR,
                   "O_CREAT"_a = O_CREAT, "O_APPEND"_a = O_APPEND, "O_EXCL"_a = O_EXCL,
                   "O_TRUNC"_a = O_TRUNC, "O_DIRECTORY"_a = O_DIRECTORY, "O_CLOEXEC"_a = O_CLOEXEC);

    m.attr("CAPIO_DEFAULT_APP_NAME")      = CAPIO_DEFAULT_APP_NAME;
    m.attr("CAPIO_DEFAULT_WORKFLOW_NAME") = CAPIO_DEFAULT_WORKFLOW_NAME;

    py11::register_exception<PyCapioException>(m, "PyCAPIOException");
    py11::register_local_exception_translator([](std::exception_ptr exception) {
        try {
            if (exception) {
                std::rethrow_exception(exception);
            }
        } catch (const CapioOsError &error) {
            const auto arguments = error.path().empty()
                                       ? py11::make_tuple(error.code(), error.what())
                                       : py11::make_tuple(error.code(), error.what(), error.path());
            const auto value     = py11::reinterpret_steal<py11::object>(
                PyObject_CallObject(PyExc_OSError, arguments.ptr()));
            if (value) { // otherwise Python has set the error of the call
                PyErr_SetObject(py11::type::handle_of(value).ptr(), value.ptr());
            }
        } catch (const CapioUnsupportedError &error) {
            PyErr_SetString(PyExc_NotImplementedError, error.what());
        }
    });

    m.def("pycapio_init", &init_capio, "Initialize CAPIO and start or attach to its server",
          py11::arg("CAPIO_DIR") = ".", py11::arg("CAPIO_APP_NAME") = CAPIO_DEFAULT_APP_NAME,
          py11::arg("CAPIO_WORKFLOW_NAME")          = CAPIO_DEFAULT_WORKFLOW_NAME,
          py11::arg("capio_server_exec_path")       = "capio_server",
          py11::arg("capio_cl_configuration_file")  = "",
          py11::arg("await_server_timeout_seconds") = PYCAPIO_DEFAULT_SERVER_TIMEOUT,
          py11::arg("variant")                      = "", ReleaseGil());

    m.def("pycapio_teardown", &teardown_capio, "Teardown CAPIO",
          py11::arg("teardown_server") = false, ReleaseGil());

    m.def("pycapio_is_initialized", &CapioClient::isConnected,
          "Whether CAPIO is initialized in this process");

    m.def("pycapio_variant", &active_variant,
          "The CAPIO variant of this module, which CAPIO_VARIANT chose");

    m.def("_resolve", &resolve_path, "Absolute path of a CAPIO path", py11::arg("path"),
          py11::arg("dir_fd") = AT_FDCWD);

    m.def("pycapio_get_capio_dir", &get_capio_dir, "Get capio directory");

    m.def("pycapio_is_capio_path", &CapioClient::isCapioPath, "Whether CAPIO handles a path",
          py11::arg("path"), py11::arg("dir_fd") = AT_FDCWD);

    m.def("pycapio_is_capio_fd", &CapioClient::isCapioFd,
          "Whether a descriptor is of a CAPIO file", py11::arg("fd"));

    m.def("_fd_path", &fd_path, "Path of the CAPIO file of a descriptor", py11::arg("fd"));

    register_posix_bindings(m);

    register_IO_wrapper<IOMode::Text>(m, "PyCapioTextIOWrapper", 4096);

    register_IO_wrapper<IOMode::Binary>(m, "PyCapioBinaryIOWrapper", 16 * 1024);

    py11::class_<CapioDirEntry>(m, "DirEntry")
        .def_property_readonly("name", &CapioDirEntry::name)
        .def_property_readonly("path", &CapioDirEntry::path)
        .def("__fspath__", &CapioDirEntry::path)
        .def("inode", &CapioDirEntry::inode)
        .def("is_dir", &CapioDirEntry::is_dir, py11::arg("follow_symlinks") = true, ReleaseGil())
        .def("is_file", &CapioDirEntry::is_file, py11::arg("follow_symlinks") = true, ReleaseGil())
        .def("is_symlink", &CapioDirEntry::is_symlink, ReleaseGil());
    m.attr("DirEntry").attr("stat") = py11::cpp_function(
        [stat = m.attr("pycapio_stat")](const CapioDirEntry &self, const bool follow_symlinks) {
            return stat(self.path(), "follow_symlinks"_a = follow_symlinks);
        },
        py11::name("stat"), py11::is_method(m.attr("DirEntry")),
        py11::arg("follow_symlinks") = true);

    py11::class_<ScandirIteratorWrapper>(m, "PyCapioScandirWrapper")
        .def(py11::init<const std::filesystem::path &>(), py11::arg("path"), ReleaseGil())
        .def("__iter__", &ScandirIteratorWrapper::iter,
             py11::return_value_policy::reference_internal)
        .def("__next__",
             [](ScandirIteratorWrapper &self) {
                 std::optional<CapioDirEntry> entry;
                 {
                     const py11::gil_scoped_release release;
                     entry = self.next();
                 }
                 if (!entry) {
                     throw py11::stop_iteration();
                 }
                 return std::move(*entry);
             })
        .def("close", &ScandirIteratorWrapper::close, ReleaseGil())
        .def(
            "__enter__", [](ScandirIteratorWrapper &self) { return &self; },
            py11::return_value_policy::reference_internal)
        .def("__exit__", [](ScandirIteratorWrapper &self, const py11::args &) {
            self.close();
            return false;
        });

    py11::class_<OsPath>(m, "PyCapioPath")
        .def_static("exists", &OsPath::exists, ReleaseGil())
        .def_static("isfile", &OsPath::isfile, ReleaseGil())
        .def_static("isdir", &OsPath::isdir, ReleaseGil())
        .def_static("getsize", &OsPath::getsize, ReleaseGil())
        .def_static("join",
                    [](const std::filesystem::path &path, const py11::args &paths) {
                        std::string joined = path.string();
                        for (const auto &next : paths) {
                            joined = OsPath::join(joined, next.cast<std::filesystem::path>());
                        }
                        return joined;
                    })
        .def_static("basename", &OsPath::basename)
        .def_static("dirname", &OsPath::dirname)
        .def_static("abspath", &OsPath::abspath)
        .def_static("splitext", &OsPath::splitext)
        .def_static("isabs", &OsPath::isabs)
        .def_static("normpath", &OsPath::normpath)
        .def_static("relpath", &OsPath::relpath, py11::arg("path"), py11::arg("start") = ".")
        .def_static("getmtime", &OsPath::getmtime, ReleaseGil())
        .def_static("samefile", &OsPath::samefile, ReleaseGil())
        .def_static("split", &OsPath::split)
        .def_static("normcase", &OsPath::normcase)
        .def_static("realpath", &OsPath::realpath);

    // A process that ends without a teardown would lose what is still in the write cache. What is
    // registered later, as the teardown of CapioContext, runs first
    py11::module_::import("atexit").attr("register")(
        py11::cpp_function([] { teardown_capio(false); }, ReleaseGil()));
}
