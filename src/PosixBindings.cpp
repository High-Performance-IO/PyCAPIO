#include "PosixBindings.hpp"

#include <cerrno>
#include <climits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <pybind11/stl.h>
#include <pybind11/stl/filesystem.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#pragma GCC visibility push(default)
#include <libcapio.hpp>
#pragma GCC visibility pop

#include "Errors.hpp"
#include "OsSystem.hpp"
#include "ScandirIteratorWrapper.hpp"
#include "common/platform.hpp"

namespace py = pybind11;
using Path   = std::filesystem::path;

namespace {

/// Raise OSError, with @p path if there is one, when @p result is a negated errno value
long check(const long result, const Path &path = {}) {
    if (result < 0) {
        throw CapioOsError(static_cast<int>(-result), path.native());
    }
    return result;
}

/// Run @p call without the GIL, as a CapioClient call may wait for another process or thread,
/// and raise OSError, with @p path, if it fails
template <typename Call> long call(const Call call, const Path &path = {}) {
    const long result = [&] {
        const py::gil_scoped_release release;
        return call();
    }();
    return check(result, path);
}

py::object make_stat(const struct stat &info) {
    const auto seconds = [](const timespec &time) {
        return static_cast<double>(time.tv_sec) + 1e-9 * static_cast<double>(time.tv_nsec);
    };
    const auto nanoseconds = [](const timespec &time) {
        return static_cast<long long>(time.tv_sec) * 1000000000LL + time.tv_nsec;
    };
    py::dict extra;
    extra["st_atime"]    = seconds(info.st_atim);
    extra["st_mtime"]    = seconds(info.st_mtim);
    extra["st_ctime"]    = seconds(info.st_ctim);
    extra["st_atime_ns"] = nanoseconds(info.st_atim);
    extra["st_mtime_ns"] = nanoseconds(info.st_mtim);
    extra["st_ctime_ns"] = nanoseconds(info.st_ctim);
    extra["st_blksize"]  = info.st_blksize;
    extra["st_blocks"]   = info.st_blocks;
    extra["st_rdev"]     = info.st_rdev;
    for (const auto &[name, value] : OsSystem::own_stat_fields(info)) {
        extra[name.c_str()] = value;
    }
    return py::module_::import("os").attr("stat_result")(
        py::make_tuple(info.st_mode, info.st_ino, info.st_dev, info.st_nlink, info.st_uid,
                       info.st_gid, info.st_size, info.st_atim.tv_sec, info.st_mtim.tv_sec,
                       info.st_ctim.tv_sec),
        extra);
}

py::object stat_path(const Path &path, const int dirfd, const bool follow_symlinks) {
    struct stat info{};
    const int flags = follow_symlinks ? 0 : AT_SYMLINK_NOFOLLOW;
    call([&] { return CapioClient::fstatAt(dirfd, path.c_str(), &info, flags); }, path);
    return make_stat(info);
}

/// The buffers of a readv or writev, kept alive during the call
class Buffers {
    std::vector<py::buffer_info> _infos;
    std::vector<iovec> _vectors;

  public:
    Buffers(const py::iterable &buffers, const bool writable) {
        for (const auto &item : buffers) {
            const auto &info = _infos.emplace_back(
                py::reinterpret_borrow<py::object>(item).cast<py::buffer>().request(writable));
            _vectors.push_back({info.ptr, static_cast<size_t>(info.size * info.itemsize)});
        }
    }

    [[nodiscard]] const iovec *data() const { return _vectors.data(); }
    [[nodiscard]] int size() const { return static_cast<int>(_vectors.size()); }
};

/// Run a call that fills a buffer, and return what it wrote there
template <typename Read> py::bytes read_bytes(const long size, const Read read) {
    if (size < 0) {
        throw CapioOsError(EINVAL);
    }
    std::string data(size, '\0');
    data.resize(call([&] { return read(data.data()); }));
    return {data};
}

/// The value of an extended attribute, or a list of names: their size is not known before
template <typename Read> std::string read_attribute(const Read read) {
    std::string data(64 * 1024, '\0'); // the largest one Linux has
    data.resize(read(data.data(), data.size()));
    return data;
}

void register_descriptors(py::module_ &m) {
    m.def(
        "pycapio_open",
        [](const Path &path, const int flags, const mode_t mode, const int dir_fd) {
            return static_cast<int>(
                call([&] { return CapioClient::openAt(dir_fd, path.c_str(), flags, mode); }, path));
        },
        "Open a file and return its descriptor", py::arg("path"), py::arg("flags"),
        py::arg("mode") = 0777, py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_close", [](const int fd) { call([&] { return CapioClient::close(fd); }); },
        "Close a descriptor", py::arg("fd"));
    m.def(
        "pycapio_close_range",
        [](const unsigned first, const unsigned last, const unsigned flags) {
            call([&] { return CapioClient::closeRange(first, last, flags); });
        },
        "Close the descriptors from first to last, both included", py::arg("first"),
        py::arg("last"), py::arg("flags") = 0);
    m.def(
        "pycapio_dup", [](const int fd) { return call([&] { return CapioClient::dup(fd); }); },
        "Duplicate a descriptor", py::arg("fd"));
    m.def(
        "pycapio_dup2",
        [](const int fd, const int fd2, const bool inheritable) {
            return call([&] {
                if (fd == fd2) {
                    const long result = CapioClient::fcntl(fd, F_GETFD);
                    return result < 0 ? result : static_cast<long>(fd2);
                }
                return inheritable ? CapioClient::dup2(fd, fd2)
                                   : CapioClient::dup3(fd, fd2, O_CLOEXEC);
            });
        },
        "Duplicate a descriptor onto another one", py::arg("fd"), py::arg("fd2"),
        py::arg("inheritable") = true);
    m.def(
        "pycapio_fcntl",
        [](const int fd, const int cmd, const long arg) {
            return call([&] { return CapioClient::fcntl(fd, cmd, arg); });
        },
        "Operate on a descriptor, with an integer argument", py::arg("fd"), py::arg("cmd"),
        py::arg("arg") = 0);
    m.def(
        "pycapio_ioctl",
        [](const int fd, const unsigned long request, const long arg) {
            return call([&] { return CapioClient::ioctl(fd, request, arg); });
        },
        "Control a device, with an integer argument", py::arg("fd"), py::arg("request"),
        py::arg("arg") = 0);
    m.def(
        "pycapio_lseek",
        [](const int fd, const off_t offset, const int whence) {
            return call([&] { return CapioClient::lseek(fd, offset, whence); });
        },
        "Move the offset of a descriptor", py::arg("fd"), py::arg("offset"),
        py::arg("whence") = SEEK_SET);
}

void register_data(py::module_ &m) {
    m.def(
        "pycapio_read",
        [](const int fd, const long n) {
            return read_bytes(n, [&](char *data) { return CapioClient::read(fd, data, n); });
        },
        "Read at most n bytes", py::arg("fd"), py::arg("n"));
    m.def(
        "pycapio_pread",
        [](const int fd, const long n, const off_t offset) {
            return read_bytes(
                n, [&](char *data) { return CapioClient::pread(fd, data, n, offset); });
        },
        "Read at most n bytes at an offset", py::arg("fd"), py::arg("n"), py::arg("offset"));
    m.def(
        "pycapio_readv",
        [](const int fd, const py::iterable &buffers) {
            const Buffers vectors(buffers, true);
            return call([&] { return CapioClient::readv(fd, vectors.data(), vectors.size()); });
        },
        "Read into writable buffers", py::arg("fd"), py::arg("buffers"));
    m.def(
        "pycapio_preadv",
        [](const int fd, const py::iterable &buffers, const off_t offset) {
            const Buffers vectors(buffers, true);
            return call(
                [&] { return CapioClient::preadv(fd, vectors.data(), vectors.size(), offset); });
        },
        "Read into writable buffers at an offset", py::arg("fd"), py::arg("buffers"),
        py::arg("offset"));
    m.def(
        "pycapio_write",
        [](const int fd, const py::buffer &data) {
            const auto info  = data.request();
            const auto bytes = static_cast<const char *>(info.ptr);
            const auto size  = static_cast<size_t>(info.size * info.itemsize);
            return call([&] { return CapioClient::write(fd, bytes, size); });
        },
        "Write bytes", py::arg("fd"), py::arg("data"));
    m.def(
        "pycapio_writev",
        [](const int fd, const py::iterable &buffers) {
            const Buffers vectors(buffers, false);
            return call([&] { return CapioClient::writev(fd, vectors.data(), vectors.size()); });
        },
        "Write buffers", py::arg("fd"), py::arg("buffers"));
    m.def(
        "pycapio_fsync", [](const int fd) { call([&] { return CapioClient::fsync(fd); }); },
        "Make what was written to a descriptor durable", py::arg("fd"));
    m.def("pycapio_flush", &CapioClient::flush, "Send the server the data still in the write cache",
          py::call_guard<py::gil_scoped_release>());
    m.def(
        "pycapio_sync_file_range",
        [](const int fd, const off_t offset, const off_t nbytes, const unsigned flags) {
            call([&] { return CapioClient::syncFileRange(fd, offset, nbytes, flags); });
        },
        "Sync a part of a file", py::arg("fd"), py::arg("offset"), py::arg("nbytes"),
        py::arg("flags"));

    using Offset          = std::optional<off_t>;
    const auto pointer_to = [](Offset &offset) { return offset ? &*offset : nullptr; };
    m.def(
        "pycapio_copy_file_range",
        [pointer_to](const int src, const int dst, const long count, Offset offset_src,
                     Offset offset_dst) {
            return call([&] {
                return CapioClient::copyFileRange(src, pointer_to(offset_src), dst,
                                                  pointer_to(offset_dst), count);
            });
        },
        "Copy bytes from a file to another", py::arg("src"), py::arg("dst"), py::arg("count"),
        py::arg("offset_src") = py::none(), py::arg("offset_dst") = py::none());
    m.def(
        "pycapio_sendfile",
        [pointer_to](const int out_fd, const int in_fd, Offset offset, const long count) {
            return call(
                [&] { return CapioClient::sendfile(out_fd, in_fd, pointer_to(offset), count); });
        },
        "Copy bytes between descriptors", py::arg("out_fd"), py::arg("in_fd"), py::arg("offset"),
        py::arg("count"));
    m.def(
        "pycapio_splice",
        [pointer_to](const int src, const int dst, const long count, Offset offset_src,
                     Offset offset_dst, const unsigned flags) {
            return call([&] {
                return CapioClient::splice(src, pointer_to(offset_src), dst, pointer_to(offset_dst),
                                           count, flags);
            });
        },
        "Move bytes to or from a pipe", py::arg("src"), py::arg("dst"), py::arg("count"),
        py::arg("offset_src") = py::none(), py::arg("offset_dst") = py::none(),
        py::arg("flags") = 0);
}

void register_metadata(py::module_ &m) {
    m.def("pycapio_stat", &stat_path, "Metadata of a path", py::arg("path"),
          py::arg("dir_fd") = AT_FDCWD, py::arg("follow_symlinks") = true);
    m.def(
        "pycapio_lstat",
        [](const Path &path, const int dir_fd) { return stat_path(path, dir_fd, false); },
        "Metadata of a path, not following symbolic links", py::arg("path"),
        py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_fstat",
        [](const int fd) {
            struct stat info{};
            call([&] { return CapioClient::fstat(fd, &info); });
            return make_stat(info);
        },
        "Metadata of a descriptor", py::arg("fd"));
    m.def(
        "pycapio_statx",
        [](const Path &path, const int flags, const unsigned mask, const int dir_fd) {
            struct statx info{};
            call([&] { return CapioClient::statx(dir_fd, path.c_str(), flags, mask, &info); },
                 path);
            const auto time = [](const statx_timestamp &from) {
                return static_cast<long long>(from.tv_sec) * 1000000000LL + from.tv_nsec;
            };
            py::dict result;
            result["stx_mask"]     = info.stx_mask;
            result["stx_mode"]     = info.stx_mode;
            result["stx_ino"]      = info.stx_ino;
            result["stx_nlink"]    = info.stx_nlink;
            result["stx_uid"]      = info.stx_uid;
            result["stx_gid"]      = info.stx_gid;
            result["stx_size"]     = info.stx_size;
            result["stx_blocks"]   = info.stx_blocks;
            result["stx_blksize"]  = info.stx_blksize;
            result["stx_atime_ns"] = time(info.stx_atime);
            result["stx_btime_ns"] = time(info.stx_btime);
            result["stx_ctime_ns"] = time(info.stx_ctime);
            result["stx_mtime_ns"] = time(info.stx_mtime);
            return result;
        },
        "Extended metadata of a path, as a dictionary", py::arg("path"), py::arg("flags") = 0,
        py::arg("mask") = STATX_BASIC_STATS | STATX_BTIME, py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_fstatfs",
        [](const int fd) {
            struct statfs info{};
            call([&] { return CapioClient::fstatfs(fd, &info); });
            py::dict result;
            result["f_type"]    = static_cast<long>(info.f_type);
            result["f_bsize"]   = static_cast<long>(info.f_bsize);
            result["f_blocks"]  = info.f_blocks;
            result["f_bfree"]   = info.f_bfree;
            result["f_bavail"]  = info.f_bavail;
            result["f_files"]   = info.f_files;
            result["f_ffree"]   = info.f_ffree;
            result["f_namelen"] = OsSystem::name_max(info);
            return result;
        },
        "Metadata of the file system of a descriptor, as a dictionary", py::arg("fd"));
    m.def(
        "pycapio_access",
        [](const Path &path, const int mode, const int dir_fd) {
            const py::gil_scoped_release release;
            return CapioClient::faccessAt(dir_fd, path.c_str(), mode, 0) == 0;
        },
        "Whether a path can be accessed", py::arg("path"), py::arg("mode"),
        py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_chmod",
        [](const Path &path, const mode_t mode, const int dir_fd) {
            call([&] { return CapioClient::fchmodAt(dir_fd, path.c_str(), mode, 0); }, path);
        },
        "Change the permissions of a path", py::arg("path"), py::arg("mode"),
        py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_fchmod",
        [](const int fd, const mode_t mode) {
            call([&] { return CapioClient::fchmod(fd, mode); });
        },
        "Change the permissions of a descriptor", py::arg("fd"), py::arg("mode"));
    // -1 leaves an owner as it is
    m.def(
        "pycapio_chown",
        [](const Path &path, const long uid, const long gid, const int dir_fd,
           const bool follow_symlinks) {
            const int flags = follow_symlinks ? 0 : AT_SYMLINK_NOFOLLOW;
            call(
                [&] {
                    return CapioClient::fchownAt(dir_fd, path.c_str(), static_cast<uid_t>(uid),
                                                 static_cast<gid_t>(gid), flags);
                },
                path);
        },
        "Change the owner of a path", py::arg("path"), py::arg("uid"), py::arg("gid"),
        py::arg("dir_fd") = AT_FDCWD, py::arg("follow_symlinks") = true);
    m.def(
        "pycapio_fchown",
        [](const int fd, const long uid, const long gid) {
            call([&] {
                return CapioClient::fchown(fd, static_cast<uid_t>(uid), static_cast<gid_t>(gid));
            });
        },
        "Change the owner of a descriptor", py::arg("fd"), py::arg("uid"), py::arg("gid"));
    m.def(
        "pycapio_getxattr",
        [](const Path &path, const std::string &name, const bool follow_symlinks) {
            return py::bytes(read_attribute([&](char *data, const size_t size) {
                return call(
                    [&] {
                        return follow_symlinks
                                   ? CapioClient::getxattr(path.c_str(), name.c_str(), data, size)
                                   : CapioClient::lgetxattr(path.c_str(), name.c_str(), data, size);
                    },
                    path);
            }));
        },
        "Value of an extended attribute of a path", py::arg("path"), py::arg("name"),
        py::arg("follow_symlinks") = true);
    m.def(
        "pycapio_fgetxattr",
        [](const int fd, const std::string &name) {
            return py::bytes(read_attribute([&](char *data, const size_t size) {
                return call(
                    [&] { return CapioClient::fgetxattr(fd, name.c_str(), data, size); });
            }));
        },
        "Value of an extended attribute of a descriptor", py::arg("fd"), py::arg("name"));
    m.def(
        "pycapio_flistxattr",
        [](const int fd) {
            const auto names = read_attribute([&](char *data, const size_t size) {
                return call([&] { return CapioClient::flistxattr(fd, data, size); });
            });
            std::vector<std::string> result;
            for (size_t start = 0; start < names.size(); start += result.back().size() + 1) {
                result.emplace_back(names.c_str() + start);
            }
            return result;
        },
        "Names of the extended attributes of a descriptor", py::arg("fd"));
}

void register_directories(py::module_ &m) {
    m.def(
        "pycapio_mkdir",
        [](const Path &path, const mode_t mode, const int dir_fd) {
            call([&] { return CapioClient::mkdirAt(dir_fd, path.c_str(), mode); }, path);
        },
        "Create a directory", py::arg("path"), py::arg("mode") = 0777,
        py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_rmdir",
        [](const Path &path, const int dir_fd) {
            call([&] { return CapioClient::unlinkAt(dir_fd, path.c_str(), AT_REMOVEDIR); }, path);
        },
        "Remove a directory", py::arg("path"), py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_unlink",
        [](const Path &path, const int dir_fd) {
            call([&] { return CapioClient::unlinkAt(dir_fd, path.c_str(), 0); }, path);
        },
        "Remove a file", py::arg("path"), py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_rename",
        [](const Path &src, const Path &dst, const int src_dir_fd, const int dst_dir_fd,
           const unsigned flags) {
            call(
                [&] {
                    return CapioClient::renameAt2(src_dir_fd, src.c_str(), dst_dir_fd, dst.c_str(),
                                                  flags);
                },
                src);
        },
        "Rename a file or a directory", py::arg("src"), py::arg("dst"),
        py::arg("src_dir_fd") = AT_FDCWD, py::arg("dst_dir_fd") = AT_FDCWD, py::arg("flags") = 0);
    m.def(
        "pycapio_listdir",
        [](const Path &path) {
            std::vector<std::string> names;
            const py::gil_scoped_release release;
            ScandirIteratorWrapper entries(path);
            while (const auto entry = entries.next()) {
                names.push_back(entry->name());
            }
            return names;
        },
        "Names of the entries of a directory", py::arg("path") = ".");
    m.def(
        "pycapio_chdir",
        [](const Path &path) { call([&] { return CapioClient::chdir(path.c_str()); }, path); },
        "Change the current directory", py::arg("path"));
    m.def(
        "pycapio_fchdir", [](const int fd) { call([&] { return CapioClient::fchdir(fd); }); },
        "Change the current directory to the one of a descriptor", py::arg("fd"));
    m.def(
        "pycapio_getcwd",
        [] {
            std::string path(PATH_MAX, '\0');
            call([&] { return CapioClient::getcwd(path.data(), path.size()); });
            return std::string(path.c_str());
        },
        "The current directory");
}

void register_process(py::module_ &m) {
    m.def(
        "pycapio_umask",
        [](const mode_t mask) { return call([&] { return CapioClient::umask(mask); }); },
        "Set the umask, and return the previous one", py::arg("mask"));
    m.def(
        "pycapio_execve",
        [](const Path &path, std::vector<std::string> argv, const py::dict &env) {
            std::vector<std::string> variables;
            for (const auto &[name, value] : env) {
                variables.push_back(name.cast<std::string>() + "=" + value.cast<std::string>());
            }
            const auto pointers = [](std::vector<std::string> &strings) {
                std::vector<char *> result;
                for (auto &string : strings) {
                    result.push_back(string.data());
                }
                result.push_back(nullptr);
                return result;
            };
            const auto arguments = pointers(argv), environment = pointers(variables);
            call(
                [&] {
                    return CapioClient::execve(path.c_str(), arguments.data(), environment.data());
                },
                path);
        },
        "Replace the program: one that uses CAPIO too inherits the CAPIO descriptors",
        py::arg("path"), py::arg("argv"), py::arg("env"));
    m.def("_fork_prepare", &CapioClient::forkPrepare, py::call_guard<py::gil_scoped_release>());
    m.def("_fork_parent", &CapioClient::forkParent, py::arg("child"),
          py::call_guard<py::gil_scoped_release>());
    m.def("_fork_child", &CapioClient::forkChild);
}

} // namespace

void register_posix_bindings(py::module_ &m) {
    register_descriptors(m);
    register_data(m);
    register_metadata(m);
    register_directories(m);
    register_process(m);
}
