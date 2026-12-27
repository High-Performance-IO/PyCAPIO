#include "Platform.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "common/constants.hpp"
#include "common/dirent.hpp"

#ifdef __APPLE__
#include <dirent.h>
#include <libproc.h>
#include <sys/proc.h>
#include <sys/proc_info.h>

#include "common/platform.hpp"

/// What readdir of macOS is made of. Not in its headers
extern "C" ssize_t __getdirentries64(int fd, void *buffer, size_t size, off_t *position);

namespace {

/// A call that fails with @p error
int failure(const int error) {
    errno = error;
    return -1;
}

/// The size of a shared memory object, or -1 if it does not exist
off_t shm_size(const std::string &name) {
    const int fd = shm_open(name.c_str(), O_RDONLY);
    if (fd == -1) {
        return errno == ENOENT ? -1 : 0;
    }
    struct stat info{};
    const int result = fstat(fd, &info);
    close(fd);
    return result == 0 ? info.st_size : 0;
}

} // namespace

bool Platform::shm_exists(const std::string &name) { return shm_size(name) >= 0; }

bool Platform::shm_ready(const std::string &name) { return shm_size(name) > 0; }

bool Platform::server_exists(const std::string &workflow) {
    const int fd = shm_open(workflow.c_str(), O_RDONLY);
    if (fd == -1) {
        return errno != ENOENT;
    }
    // CAPIO writes there the process id of the server, once the object has its size
    struct stat info{};
    pid_t server = 0;
    if (fstat(fd, &info) == 0 && info.st_size >= static_cast<off_t>(sizeof(pid_t))) {
        void *memory = mmap(nullptr, sizeof(pid_t), PROT_READ, MAP_SHARED, fd, 0);
        if (memory != MAP_FAILED) {
            server = *static_cast<const pid_t *>(memory);
            munmap(memory, sizeof(pid_t));
        }
    }
    close(fd);
    return server <= 0 || kill(server, 0) == 0 || errno != ESRCH;
}

void Platform::remove_stale_queue(const std::string &name) { shm_unlink(name.c_str()); }

std::string Platform::shared_file(const std::string &name) {
    char directory[PATH_MAX]{};
    const size_t length = confstr(_CS_DARWIN_USER_TEMP_DIR, directory, sizeof(directory));
    return (length > 0 && length <= sizeof(directory) ? directory : "/tmp/") + name;
}

std::string Platform::start_time(const pid_t pid) {
    proc_bsdinfo info{};
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) !=
            static_cast<int>(sizeof(info)) ||
        info.pbi_status == SZOMB) {
        return "";
    }
    return std::to_string(info.pbi_start_tvsec) + "." + std::to_string(info.pbi_start_tvusec);
}

std::map<std::string, std::variant<long, double>>
Platform::own_stat_fields(const struct stat &info) {
    const auto &birth = info.st_birthtimespec;
    return {{"st_flags", static_cast<long>(info.st_flags)},
            {"st_gen", static_cast<long>(info.st_gen)},
            {"st_birthtime", static_cast<double>(birth.tv_sec) + 1e-9 * birth.tv_nsec}};
}

long Platform::name_max(const struct statfs &) { return NAME_MAX; }

std::optional<std::string> Platform::descriptor_path(const int fd) {
    char path[MAXPATHLEN]{};
    if (fcntl(fd, F_GETPATH, path) == -1) {
        return {};
    }
    return path;
}

int Platform::close_range(const unsigned first, const unsigned last, const unsigned flags) {
    if (first > last) {
        return failure(EINVAL);
    }
    const auto end = std::min<long>(last, getdtablesize() - 1L);
    for (long fd = first; fd <= end; ++fd) {
        if ((flags & CLOSE_RANGE_CLOEXEC) != 0) {
            fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
        } else {
            close(static_cast<int>(fd));
        }
    }
    return 0;
}

int Platform::dup3(const int fd, const int fd2, const int flags) {
    if (fd == fd2) {
        return failure(EINVAL);
    }
    if (dup2(fd, fd2) == -1) {
        return -1;
    }
    if ((flags & O_CLOEXEC) != 0) {
        fcntl(fd2, F_SETFD, FD_CLOEXEC);
    }
    return fd2;
}

int Platform::statx(const int dirfd, const char *path, const int flags, unsigned,
                    struct statx *to) {
    struct stat info{};
    const int result = path == nullptr || (path[0] == '\0' && (flags & AT_EMPTY_PATH) != 0)
                           ? (dirfd == AT_FDCWD ? stat(".", &info) : fstat(dirfd, &info))
                           : fstatat(dirfd, path, &info, flags & AT_SYMLINK_NOFOLLOW);
    if (result == -1) {
        return -1;
    }
    const auto time = [](const timespec &from) {
        return statx_timestamp{from.tv_sec, static_cast<__u32>(from.tv_nsec), 0};
    };
    *to             = {};
    to->stx_mask    = STATX_BASIC_STATS | STATX_BTIME;
    to->stx_blksize = info.st_blksize;
    to->stx_nlink   = info.st_nlink;
    to->stx_uid     = info.st_uid;
    to->stx_gid     = info.st_gid;
    to->stx_mode    = info.st_mode;
    to->stx_ino     = info.st_ino;
    to->stx_size    = info.st_size;
    to->stx_blocks  = info.st_blocks;
    to->stx_atime   = time(info.st_atimespec);
    to->stx_btime   = time(info.st_birthtimespec);
    to->stx_ctime   = time(info.st_ctimespec);
    to->stx_mtime   = time(info.st_mtimespec);
    return 0;
}

int Platform::renameat2(const int from_dir, const char *from, const int to_dir, const char *to,
                        const unsigned flags) {
    unsigned options = 0;
    if ((flags & RENAME_NOREPLACE) != 0) {
        options |= RENAME_EXCL;
    }
    if ((flags & RENAME_EXCHANGE) != 0) {
        options |= RENAME_SWAP;
    }
    return options == 0 ? renameat(from_dir, from, to_dir, to)
                        : renameatx_np(from_dir, from, to_dir, to, options);
}

/// Read a directory, and turn its records into those of Linux, which are shorter
long Platform::getdents64(const int fd, char *buffer, const size_t size) {
    constexpr size_t NAME = offsetof(linux_dirent64, d_name);
    std::vector<char> records(size);
    while (true) {
        off_t position   = 0;
        const long bytes = __getdirentries64(fd, records.data(), size, &position);
        if (bytes <= 0) {
            return bytes;
        }
        long written = 0;
        for (long read = 0; read < bytes;) {
            const auto *from = reinterpret_cast<const dirent *>(records.data() + read);
            read += from->d_reclen;
            if (from->d_ino == 0) { // removed
                continue;
            }
            const size_t name = std::strlen(from->d_name) + 1;
            auto *to          = reinterpret_cast<linux_dirent64 *>(buffer + written);
            to->d_ino         = from->d_ino;
            to->d_off         = static_cast<off64_t>(from->d_seekoff);
            to->d_reclen      = static_cast<unsigned short>((NAME + name + 7) & ~size_t{7});
            to->d_type        = from->d_type;
            std::memcpy(to->d_name, from->d_name, name);
            written += to->d_reclen;
        }
        if (written > 0) {
            return written;
        }
    }
}

/// Copy bytes between two descriptors. An offset that is given moves in place of the one of the
/// descriptor
long Platform::copy_file_range(const int in, loff_t *in_offset, const int out, loff_t *out_offset,
                               const size_t count, unsigned) {
    std::vector<char> buffer(std::min<size_t>(count, 1024 * 1024));
    long copied = 0;
    while (static_cast<size_t>(copied) < count) {
        const size_t wanted = std::min(buffer.size(), count - copied);
        const long bytes    = in_offset != nullptr ? pread(in, buffer.data(), wanted, *in_offset)
                                                   : read(in, buffer.data(), wanted);
        if (bytes <= 0) {
            return bytes < 0 && copied == 0 ? -1 : copied;
        }
        long written = 0;
        while (written < bytes) {
            const char *data = buffer.data() + written;
            const long done  = out_offset != nullptr
                                   ? pwrite(out, data, bytes - written, *out_offset + written)
                                   : write(out, data, bytes - written);
            if (done < 0) {
                break;
            }
            written += done;
        }
        const int error = errno;
        if (in_offset != nullptr) {
            *in_offset += written;
        } else if (written < bytes) {
            lseek(in, written - bytes, SEEK_CUR); // not copied: to be read again
        }
        if (out_offset != nullptr) {
            *out_offset += written;
        }
        copied += written;
        if (written < bytes) {
            return copied == 0 ? failure(error) : copied;
        }
    }
    return copied;
}

long Platform::sendfile(const int out, const int in, loff_t *offset, const size_t count) {
    return copy_file_range(in, offset, out, nullptr, count, 0);
}

long Platform::splice(int, loff_t *, int, loff_t *, size_t, unsigned) { return failure(ENOSYS); }

int Platform::sync_file_range(const int fd, off_t, off_t, unsigned) {
    return fsync(fd); // more than what is asked, which macOS cannot do
}

long Platform::getxattr(const char *path, const char *name, void *value, const size_t size,
                        const bool follow_symlinks) {
    return ::getxattr(path, name, value, size, 0, follow_symlinks ? 0 : XATTR_NOFOLLOW);
}

long Platform::fgetxattr(const int fd, const char *name, void *value, const size_t size) {
    return ::fgetxattr(fd, name, value, size, 0, 0);
}

long Platform::flistxattr(const int fd, char *names, const size_t size) {
    return ::flistxattr(fd, names, size, 0);
}

#else

#include <sys/sendfile.h>
#include <sys/syscall.h>

bool Platform::shm_exists(const std::string &name) {
    return access(("/dev/shm/" + name).c_str(), F_OK) == 0;
}

bool Platform::shm_ready(const std::string &name) {
    struct stat info{};
    return stat(("/dev/shm/" + name).c_str(), &info) == 0 && info.st_size > 0;
}

bool Platform::server_exists(const std::string &workflow) { return shm_exists(workflow); }

void Platform::remove_stale_queue(const std::string &) {}

std::string Platform::shared_file(const std::string &name) { return "/dev/shm/" + name; }

std::string Platform::start_time(const pid_t pid) {
    std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
    std::string stat;
    std::getline(file, stat);
    const auto name_end = stat.rfind(')'); // the name may have spaces
    if (name_end == std::string::npos) {
        return "";
    }
    std::stringstream fields(stat.substr(name_end + 1));
    std::string field;
    fields >> field;
    if (field == "Z" || field == "X") {
        return "";
    }
    for (int i = 0; i < 19; ++i) {
        fields >> field;
    }
    return field;
}

std::map<std::string, std::variant<long, double>> Platform::own_stat_fields(const struct stat &) {
    return {};
}

long Platform::name_max(const struct statfs &info) { return info.f_namelen; }

std::optional<std::string> Platform::descriptor_path(const int fd) {
    char path[PATH_MAX + 1]{};
    const auto link = "/proc/self/fd/" + std::to_string(fd);
    if (readlink(link.c_str(), path, PATH_MAX) < 0) {
        return {};
    }
    return path;
}

// glibc 2.28, which the wheels are built with, has no wrapper of close_range and getdents64

int Platform::close_range(const unsigned first, const unsigned last, const unsigned flags) {
#ifdef SYS_close_range
    return static_cast<int>(::syscall(SYS_close_range, first, last, flags));
#else
    static_cast<void>(first), static_cast<void>(last), static_cast<void>(flags);
    errno = ENOSYS;
    return -1;
#endif
}

int Platform::dup3(const int fd, const int fd2, const int flags) { return ::dup3(fd, fd2, flags); }

int Platform::statx(const int dirfd, const char *path, const int flags, const unsigned mask,
                    struct statx *info) {
    return ::statx(dirfd, path, flags, mask, info);
}

int Platform::renameat2(const int from_dir, const char *from, const int to_dir, const char *to,
                        const unsigned flags) {
    return ::renameat2(from_dir, from, to_dir, to, flags);
}

long Platform::getdents64(const int fd, char *buffer, const size_t size) {
    return ::syscall(SYS_getdents64, fd, buffer, size);
}

long Platform::copy_file_range(const int in, loff_t *in_offset, const int out, loff_t *out_offset,
                               const size_t count, const unsigned flags) {
    return ::copy_file_range(in, in_offset, out, out_offset, count, flags);
}

long Platform::sendfile(const int out, const int in, loff_t *offset, const size_t count) {
    return ::sendfile(out, in, offset, count);
}

long Platform::splice(const int in, loff_t *in_offset, const int out, loff_t *out_offset,
                      const size_t count, const unsigned flags) {
    return ::splice(in, in_offset, out, out_offset, count, flags);
}

int Platform::sync_file_range(const int fd, const off_t offset, const off_t count,
                              const unsigned flags) {
    return ::sync_file_range(fd, offset, count, flags);
}

long Platform::getxattr(const char *path, const char *name, void *value, const size_t size,
                        const bool follow_symlinks) {
    return follow_symlinks ? ::getxattr(path, name, value, size)
                           : ::lgetxattr(path, name, value, size);
}

long Platform::fgetxattr(const int fd, const char *name, void *value, const size_t size) {
    return ::fgetxattr(fd, name, value, size);
}

long Platform::flistxattr(const int fd, char *names, const size_t size) {
    return ::flistxattr(fd, names, size);
}

#endif
