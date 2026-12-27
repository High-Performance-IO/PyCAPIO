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
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/uio.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "handlers/capio_close.hpp"
#include "handlers/capio_copy.hpp"
#include "handlers/capio_descriptor.hpp"
#include "handlers/capio_directory.hpp"
#include "handlers/capio_metadata.hpp"
#include "handlers/capio_process.hpp"
#include "handlers/capio_read.hpp"
#include "handlers/capio_stat.hpp"
#include "handlers/capio_write.hpp"

#include "CapioClient.hpp"
#include "Platform.hpp"
#include "ScandirIteratorWrapper.hpp"
#include "libcapio.hpp"

namespace py = pybind11;
using Path   = std::filesystem::path;

namespace {

/// Run a call without the GIL: it may wait for another process, or thread. See libcapio_run()
template <typename Handler, typename Kernel>
long invoke(const Handler handler, const Kernel kernel) {
    const py::gil_scoped_release release;
    return libcapio_run(handler, kernel);
}

long check(const long result, const std::string &path = "") {
    if (result < 0) {
        throw CapioOsError(static_cast<int>(-result), path);
    }
    return result;
}

/// Run a call, and raise OSError if it fails
template <typename Handler, typename Kernel> long call(const Handler handler, const Kernel kernel) {
    return check(invoke(handler, kernel));
}

/// A path and its directory, as the *at() calls take them
struct Target {
    std::string path;
    int dirfd;

    Target(const Path &path, const int dirfd) : path(libcapio_resolve(path, dirfd)), dirfd(dirfd) {}

    [[nodiscard]] const char *name() const { return path.c_str(); }
};

/// Run a call on a path, and raise OSError with the path if it fails
template <typename Handler, typename Kernel>
long call_at(const Target &target, const Handler handler, const Kernel kernel) {
    return check(invoke(handler, kernel), target.path);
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
    for (const auto &[name, value] : Platform::own_stat_fields(info)) {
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
    const Target target(path, dirfd);
    const int flags = follow_symlinks ? 0 : AT_SYMLINK_NOFOLLOW;
    call_at(
        target, [&] { return CapioStat::fstatat(dirfd, target.name(), &info, flags); },
        [&] { return ::fstatat(dirfd, target.name(), &info, flags); });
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
    [[nodiscard]] long size() const { return static_cast<long>(_vectors.size()); }
};

/// Run a system call that fills a buffer, and return what it wrote there
template <typename Read> py::bytes read_bytes(const long size, const Read read) {
    if (size < 0) {
        throw CapioOsError(EINVAL);
    }
    std::string data(size, '\0');
    data.resize(check(read(data.data())));
    return {data};
}

/// The value of an extended attribute, or a list of names: their size is not known before
template <typename Read> std::string read_attribute(const Read read) {
    std::string data(64 * 1024, '\0'); // the largest one Linux has
    data.resize(read(data.data(), static_cast<long>(data.size())));
    return data;
}

void register_descriptors(py::module_ &m) {
    m.def(
        "pycapio_open",
        [](const Path &path, const int flags, const mode_t mode, const int dir_fd) {
            const auto fd = [&] {
                const py::gil_scoped_release release;
                return libcapio_open(path, flags, mode, dir_fd);
            }();
            return check(fd, path);
        },
        "Open a file and return its descriptor", py::arg("path"), py::arg("flags"),
        py::arg("mode") = 0777, py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_close",
        [](const int fd) {
            call([&] { return CapioClose::close(fd); }, [&] { return ::close(fd); });
        },
        "Close a descriptor", py::arg("fd"));
    m.def(
        "pycapio_close_range",
        [](const unsigned first, const unsigned last, const unsigned flags) {
            call([&] { return CapioClose::closeRange(first, last, flags); },
                 [&] { return Platform::close_range(first, last, flags); });
        },
        "Close the descriptors from first to last, both included", py::arg("first"),
        py::arg("last"), py::arg("flags") = 0);
    m.def(
        "pycapio_dup",
        [](const int fd) {
            return call([&] { return CapioDescriptor::dup(fd); }, [&] { return ::dup(fd); });
        },
        "Duplicate a descriptor", py::arg("fd"));
    m.def(
        "pycapio_dup2",
        [](const int fd, const int fd2, const bool inheritable) {
            if (fd == fd2) { // an error for dup3
                check(libcapio_fcntl(fd, F_GETFD));
                return static_cast<long>(fd2);
            }
            const int flags = inheritable ? 0 : O_CLOEXEC;
            return call([&] { return CapioDescriptor::dupOnto(fd, fd2, flags, true); },
                        [&] { return Platform::dup3(fd, fd2, flags); });
        },
        "Duplicate a descriptor onto another one", py::arg("fd"), py::arg("fd2"),
        py::arg("inheritable") = true);
    m.def(
        "pycapio_fcntl",
        [](const int fd, const int cmd, const long arg) {
            return check(libcapio_fcntl(fd, cmd, arg));
        },
        "Operate on a descriptor, with an integer argument", py::arg("fd"), py::arg("cmd"),
        py::arg("arg") = 0);
    m.def(
        "pycapio_ioctl",
        [](const int fd, const unsigned long request, const long arg) {
            return call([&] { return CapioProcess::ioctl(fd, request, arg); },
                        [&] { return ::ioctl(fd, request, arg); });
        },
        "Control a device, with an integer argument", py::arg("fd"), py::arg("request"),
        py::arg("arg") = 0);
    m.def(
        "pycapio_lseek",
        [](const int fd, const long offset, const int whence) {
            return check(libcapio_lseek(fd, offset, whence));
        },
        "Move the offset of a descriptor", py::arg("fd"), py::arg("offset"),
        py::arg("whence") = SEEK_SET);
}

void register_data(py::module_ &m) {
    m.def(
        "pycapio_read",
        [](const int fd, const long n) {
            return read_bytes(n, [&](char *data) {
                const py::gil_scoped_release release;
                return libcapio_read(fd, data, n);
            });
        },
        "Read at most n bytes", py::arg("fd"), py::arg("n"));
    m.def(
        "pycapio_pread",
        [](const int fd, const long n, const long offset) {
            return read_bytes(n, [&](char *data) {
                return invoke([&] { return CapioRead::pread(fd, n, offset); },
                              [&] { return ::pread(fd, data, n, offset); });
            });
        },
        "Read at most n bytes at an offset", py::arg("fd"), py::arg("n"), py::arg("offset"));
    m.def(
        "pycapio_readv",
        [](const int fd, const py::iterable &buffers) {
            const Buffers vectors(buffers, true);
            return call([&] { return CapioRead::readv(fd, vectors.data(), vectors.size()); },
                        [&] { return ::readv(fd, vectors.data(), vectors.size()); });
        },
        "Read into writable buffers", py::arg("fd"), py::arg("buffers"));
    m.def(
        "pycapio_preadv",
        [](const int fd, const py::iterable &buffers, const long offset) {
            const Buffers vectors(buffers, true);
            return call(
                [&] { return CapioRead::preadv(fd, vectors.data(), vectors.size(), offset); },
                [&] { return ::preadv(fd, vectors.data(), vectors.size(), offset); });
        },
        "Read into writable buffers at an offset", py::arg("fd"), py::arg("buffers"),
        py::arg("offset"));
    m.def(
        "pycapio_write",
        [](const int fd, const py::buffer &data) {
            const auto info  = data.request();
            const auto bytes = static_cast<const char *>(info.ptr);
            const auto size  = static_cast<size_t>(info.size * info.itemsize);
            return check([&] {
                const py::gil_scoped_release release;
                return libcapio_write(fd, bytes, size);
            }());
        },
        "Write bytes", py::arg("fd"), py::arg("data"));
    m.def(
        "pycapio_writev",
        [](const int fd, const py::iterable &buffers) {
            const Buffers vectors(buffers, false);
            return call([&] { return CapioWrite::writev(fd, vectors.data(), vectors.size()); },
                        [&] { return ::writev(fd, vectors.data(), vectors.size()); });
        },
        "Write buffers", py::arg("fd"), py::arg("buffers"));
    m.def(
        "pycapio_fsync",
        [](const int fd) {
            const auto result = [&] {
                const py::gil_scoped_release release;
                return libcapio_fsync(fd);
            }();
            check(result);
        },
        "Make what was written to a descriptor durable", py::arg("fd"));
    m.def("pycapio_flush", &libcapio_flush, "Send the server the data still in the write cache",
          py::call_guard<py::gil_scoped_release>());
    m.def(
        "pycapio_sync_file_range",
        [](const int fd, const long offset, const long nbytes, const unsigned flags) {
            call([&] { return CapioProcess::syncFileRange(fd); },
                 [&] { return Platform::sync_file_range(fd, offset, nbytes, flags); });
        },
        "Sync a part of a file", py::arg("fd"), py::arg("offset"), py::arg("nbytes"),
        py::arg("flags"));

    using Offset          = std::optional<loff_t>;
    const auto pointer_to = [](Offset &offset) { return offset ? &*offset : nullptr; };
    m.def(
        "pycapio_copy_file_range",
        [pointer_to](const int src, const int dst, const long count, Offset offset_src,
                     Offset offset_dst) {
            loff_t *from = pointer_to(offset_src), *to = pointer_to(offset_dst);
            return call([&] { return CapioCopy::copyFileRange(src, from, dst, to, count, 0); },
                        [&] { return Platform::copy_file_range(src, from, dst, to, count, 0); });
        },
        "Copy bytes from a file to another", py::arg("src"), py::arg("dst"), py::arg("count"),
        py::arg("offset_src") = py::none(), py::arg("offset_dst") = py::none());
    m.def(
        "pycapio_sendfile",
        [pointer_to](const int out_fd, const int in_fd, Offset offset, const long count) {
            loff_t *from = pointer_to(offset);
            return call([&] { return CapioCopy::sendfile(out_fd, in_fd, from, count); },
                        [&] { return Platform::sendfile(out_fd, in_fd, from, count); });
        },
        "Copy bytes between descriptors", py::arg("out_fd"), py::arg("in_fd"), py::arg("offset"),
        py::arg("count"));
    m.def(
        "pycapio_splice",
        [pointer_to](const int src, const int dst, const long count, Offset offset_src,
                     Offset offset_dst, const unsigned flags) {
            loff_t *from = pointer_to(offset_src), *to = pointer_to(offset_dst);
            return call([&] { return CapioCopy::splice(src, from, dst, count); },
                        [&] { return Platform::splice(src, from, dst, to, count, flags); });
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
            call([&] { return CapioStat::fstat(fd, &info); }, [&] { return ::fstat(fd, &info); });
            return make_stat(info);
        },
        "Metadata of a descriptor", py::arg("fd"));
    m.def(
        "pycapio_statx",
        [](const Path &path, const int flags, const unsigned mask, const int dir_fd) {
            struct statx info{};
            const Target target(path, dir_fd);
            call_at(
                target, [&] { return CapioStat::statx(dir_fd, target.name(), flags, mask, &info); },
                [&] { return Platform::statx(dir_fd, target.name(), flags, mask, &info); });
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
            call([&] { return CapioStat::fstatfs(fd, &info); },
                 [&] { return ::fstatfs(fd, &info); });
            py::dict result;
            result["f_type"]    = static_cast<long>(info.f_type);
            result["f_bsize"]   = static_cast<long>(info.f_bsize);
            result["f_blocks"]  = info.f_blocks;
            result["f_bfree"]   = info.f_bfree;
            result["f_bavail"]  = info.f_bavail;
            result["f_files"]   = info.f_files;
            result["f_ffree"]   = info.f_ffree;
            result["f_namelen"] = Platform::name_max(info);
            return result;
        },
        "Metadata of the file system of a descriptor, as a dictionary", py::arg("fd"));
    m.def(
        "pycapio_access",
        [](const Path &path, const int mode, const int dir_fd) {
            const Target target(path, dir_fd);
            return invoke([&] { return CapioStat::faccessat(dir_fd, target.name(), mode, 0); },
                          [&] { return ::faccessat(dir_fd, target.name(), mode, 0); }) == 0;
        },
        "Whether a path can be accessed", py::arg("path"), py::arg("mode"),
        py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_chmod",
        [](const Path &path, const mode_t mode, const int dir_fd) {
            const Target target(path, dir_fd);
            call_at(
                target, [&] { return CapioMetadata::fchmodat(dir_fd, target.name(), mode); },
                [&] { return ::fchmodat(dir_fd, target.name(), mode, 0); });
        },
        "Change the permissions of a path", py::arg("path"), py::arg("mode"),
        py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_fchmod",
        [](const int fd, const mode_t mode) {
            call([&] { return CapioMetadata::fchmod(fd, mode); },
                 [&] { return ::fchmod(fd, mode); });
        },
        "Change the permissions of a descriptor", py::arg("fd"), py::arg("mode"));
    // -1 leaves an owner as it is
    m.def(
        "pycapio_chown",
        [](const Path &path, const long uid, const long gid, const int dir_fd,
           const bool follow_symlinks) {
            const Target target(path, dir_fd);
            const int flags  = follow_symlinks ? 0 : AT_SYMLINK_NOFOLLOW;
            const auto user  = static_cast<uid_t>(uid);
            const auto group = static_cast<gid_t>(gid);
            call_at(
                target,
                [&] { return CapioMetadata::fchownat(dir_fd, target.name(), user, group, flags); },
                [&] { return ::fchownat(dir_fd, target.name(), user, group, flags); });
        },
        "Change the owner of a path", py::arg("path"), py::arg("uid"), py::arg("gid"),
        py::arg("dir_fd") = AT_FDCWD, py::arg("follow_symlinks") = true);
    m.def(
        "pycapio_fchown",
        [](const int fd, const long uid, const long gid) {
            const auto user  = static_cast<uid_t>(uid);
            const auto group = static_cast<gid_t>(gid);
            call([&] { return CapioMetadata::fchown(fd, user, group); },
                 [&] { return ::fchown(fd, user, group); });
        },
        "Change the owner of a descriptor", py::arg("fd"), py::arg("uid"), py::arg("gid"));
    m.def(
        "pycapio_getxattr",
        [](const Path &path, const std::string &name, const bool follow_symlinks) {
            const auto resolved = libcapio_resolve(path);
            return py::bytes(read_attribute([&](char *data, const long size) {
                return check(invoke(
                                 [&] {
                                     return follow_symlinks
                                                ? CapioMetadata::getxattr(resolved.c_str())
                                                : CapioMetadata::lgetxattr(resolved.c_str());
                                 },
                                 [&] {
                                     return Platform::getxattr(resolved.c_str(), name.c_str(), data,
                                                               size, follow_symlinks);
                                 }),
                             resolved);
            }));
        },
        "Value of an extended attribute of a path", py::arg("path"), py::arg("name"),
        py::arg("follow_symlinks") = true);
    m.def(
        "pycapio_fgetxattr",
        [](const int fd, const std::string &name) {
            return py::bytes(read_attribute([&](char *data, const long size) {
                return call([&] { return CapioMetadata::fgetxattr(fd, name.c_str()); },
                            [&] { return Platform::fgetxattr(fd, name.c_str(), data, size); });
            }));
        },
        "Value of an extended attribute of a descriptor", py::arg("fd"), py::arg("name"));
    m.def(
        "pycapio_flistxattr",
        [](const int fd) {
            const auto names = read_attribute([&](char *data, const long size) {
                return call([&] { return CapioMetadata::flistxattr(fd); },
                            [&] { return Platform::flistxattr(fd, data, size); });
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
            const Target target(path, dir_fd);
            call_at(
                target, [&] { return CapioDirectory::mkdirAt(dir_fd, target.name(), mode); },
                [&] { return ::mkdirat(dir_fd, target.name(), mode); });
        },
        "Create a directory", py::arg("path"), py::arg("mode") = 0777,
        py::arg("dir_fd") = AT_FDCWD);

    const auto remove = [](const Path &path, const int dir_fd, const int flags) {
        const Target target(path, dir_fd);
        // CAPIO ends the process that removes its root
        if (libcapio_is_capio_path(path, dir_fd) && target.path == libcapio_get_capio_dir()) {
            throw CapioOsError(flags == AT_REMOVEDIR ? EBUSY : EISDIR, target.path);
        }
        call_at(
            target, [&] { return CapioDirectory::unlinkAt(dir_fd, target.name(), flags); },
            [&] { return ::unlinkat(dir_fd, target.name(), flags); });
    };
    m.def(
        "pycapio_rmdir",
        [remove](const Path &path, const int dir_fd) { remove(path, dir_fd, AT_REMOVEDIR); },
        "Remove a directory", py::arg("path"), py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_unlink", [remove](const Path &path, const int dir_fd) { remove(path, dir_fd, 0); },
        "Remove a file", py::arg("path"), py::arg("dir_fd") = AT_FDCWD);
    m.def(
        "pycapio_rename",
        [](const Path &src, const Path &dst, const int src_dir_fd, const int dst_dir_fd,
           const unsigned flags) {
            // Files in the memory of the server are on another file system
            if (libcapio_in_memory() && libcapio_is_capio_path(src, src_dir_fd) !=
                                            libcapio_is_capio_path(dst, dst_dir_fd)) {
                throw CapioOsError(EXDEV, src);
            }
            const Target from(src, src_dir_fd), to(dst, dst_dir_fd);
            call_at(
                from,
                [&] {
                    return CapioDirectory::renameAt2(src_dir_fd, from.name(), dst_dir_fd, to.name(),
                                                     flags);
                },
                [&] {
                    return Platform::renameat2(src_dir_fd, from.name(), dst_dir_fd, to.name(),
                                               flags);
                });
        },
        "Rename a file or a directory", py::arg("src"), py::arg("dst"),
        py::arg("src_dir_fd") = AT_FDCWD, py::arg("dst_dir_fd") = AT_FDCWD, py::arg("flags") = 0);
    m.def(
        "pycapio_listdir",
        [](const Path &path) {
            std::vector<std::string> names;
            const py::gil_scoped_release release;
            ScandirIteratorWrapper entries(path);
            try {
                while (true) {
                    names.push_back(entries.next().name());
                }
            } catch (const py::stop_iteration &) {
            }
            return names;
        },
        "Names of the entries of a directory", py::arg("path") = ".");
    m.def(
        "pycapio_chdir",
        [](const Path &path) {
            const auto resolved = libcapio_resolve(path);
            check(invoke([&] { return CapioDirectory::chdir(resolved.c_str()); },
                         [&] { return ::chdir(resolved.c_str()); }),
                  resolved);
        },
        "Change the current directory", py::arg("path"));
    m.def(
        "pycapio_fchdir",
        [](const int fd) {
            call([&] { return CapioDirectory::fchdir(fd); }, [&] { return ::fchdir(fd); });
        },
        "Change the current directory to the one of a descriptor", py::arg("fd"));
    m.def(
        "pycapio_getcwd",
        [] {
            std::string path(PATH_MAX, '\0');
            check(libcapio_getcwd(path.data(), path.size()));
            return std::string(path.c_str());
        },
        "The current directory");
}

void register_process(py::module_ &m) {
    m.def(
        "pycapio_umask",
        [](const mode_t mask) {
            return call([&] { return CapioProcess::umask(mask); },
                        [&] { return static_cast<long>(::umask(mask)); });
        },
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
            check(invoke(
                      [] { return CapioProcess::execve(); },
                      [&] { return ::execve(path.c_str(), arguments.data(), environment.data()); }),
                  path);
        },
        "Replace the program: one that uses CAPIO too inherits the CAPIO descriptors",
        py::arg("path"), py::arg("argv"), py::arg("env"));
    m.def("_fork_prepare", &libcapio_fork_prepare, py::call_guard<py::gil_scoped_release>());
    m.def("_fork_parent", &libcapio_fork_parent, py::arg("child"),
          py::call_guard<py::gil_scoped_release>());
    m.def("_fork_child", &libcapio_fork_child);
}

} // namespace

void register_posix_bindings(py::module_ &m) {
    register_descriptors(m);
    register_data(m);
    register_metadata(m);
    register_directories(m);
    register_process(m);
}
