#include "interface/macos.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <sys/xattr.h>

#include "common/constants.hpp"
#include "common/dirent.hpp"

/// What readdir of macOS is made of. Not in its headers
extern "C" ssize_t __getdirentries64(int fd, void *buffer, size_t size, off_t *position);

namespace {

/// The result of a call of macOS, as a Linux system call returns it
long result(const long value) { return value == -1 ? -errno : value; }

template <typename T> T *pointer(const long value) { return reinterpret_cast<T *>(value); }

/// The directory that stands for /dev/shm: private to the user, and emptied at the restart
const std::string &shm_directory() {
    static const std::string directory = [] {
        char path[PATH_MAX]{};
        const size_t length = confstr(_CS_DARWIN_USER_TEMP_DIR, path, sizeof(path));
        return std::string(length > 0 && length <= sizeof(path) ? path : "/tmp/");
    }();
    return directory;
}

/// CAPIO keeps there the descriptors of a program that execs another one
std::string real_path(const char *path) {
    constexpr char SHM[] = "/dev/shm/";
    return std::strncmp(path, SHM, sizeof(SHM) - 1) == 0
               ? shm_directory() + (path + sizeof(SHM) - 1)
               : path;
}

int file_status(const int dirfd, const char *path, struct stat *info, const int flags) {
    if (path == nullptr || (path[0] == '\0' && (flags & AT_EMPTY_PATH) != 0)) {
        return dirfd == AT_FDCWD ? stat(".", info) : fstat(dirfd, info);
    }
    return fstatat(dirfd, path, info, flags & AT_SYMLINK_NOFOLLOW);
}

long extended_status(const int dirfd, const char *path, const int flags, struct statx *to) {
    struct stat info{};
    if (file_status(dirfd, path, &info, flags) == -1) {
        return -errno;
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

/// Read a directory, and turn its records into those of Linux, which are shorter
long directory_entries(const int fd, char *buffer, const size_t size) {
    constexpr size_t NAME = offsetof(linux_dirent64, d_name);
    std::vector<char> records(size);
    while (true) {
        off_t position   = 0;
        const long bytes = __getdirentries64(fd, records.data(), size, &position);
        if (bytes <= 0) {
            return result(bytes);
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
long copy(const int in, loff_t *in_offset, const int out, loff_t *out_offset, const size_t count) {
    std::vector<char> buffer(std::min<size_t>(count, 1024 * 1024));
    long copied = 0;
    while (static_cast<size_t>(copied) < count) {
        const size_t wanted = std::min(buffer.size(), count - copied);
        const long bytes    = in_offset != nullptr ? pread(in, buffer.data(), wanted, *in_offset)
                                                   : read(in, buffer.data(), wanted);
        if (bytes <= 0) {
            return bytes < 0 && copied == 0 ? -errno : copied;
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
            return copied == 0 ? -error : copied;
        }
    }
    return copied;
}

long close_range(const unsigned first, const unsigned last, const unsigned flags) {
    if (first > last) {
        return -EINVAL;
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

long duplicate(const int fd, const int target, const int flags) {
    if (fd == target) {
        return -EINVAL;
    }
    if (dup2(fd, target) == -1) {
        return -errno;
    }
    if ((flags & O_CLOEXEC) != 0) {
        fcntl(target, F_SETFD, FD_CLOEXEC);
    }
    return target;
}

long rename(const int from_dir, const char *from, const int to_dir, const char *to,
            const unsigned flags) {
    unsigned options = 0;
    if ((flags & RENAME_NOREPLACE) != 0) {
        options |= RENAME_EXCL;
    }
    if ((flags & RENAME_EXCHANGE) != 0) {
        options |= RENAME_SWAP;
    }
    return result(options == 0 ? renameat(from_dir, from, to_dir, to)
                               : renameatx_np(from_dir, from, to_dir, to, options));
}

/// CAPIO reads the link of /proc to know the path of a descriptor
long read_link(const int dirfd, const char *path, char *buffer, const size_t size) {
    int fd = -1;
    if (std::sscanf(path, "/proc/self/fd/%d", &fd) != 1) {
        return result(readlinkat(dirfd, path, buffer, size));
    }
    char name[MAXPATHLEN]{};
    if (fcntl(fd, F_GETPATH, name) == -1) {
        return -errno;
    }
    const size_t length = std::min(std::strlen(name), size);
    std::memcpy(buffer, name, length);
    return static_cast<long>(length);
}

} // namespace

// Stands in for syscall_no_intercept, which CAPIO's handlers call with Linux numbers. Every case
// here is a call that would not be needed if the handlers called the kernel through a platform
// layer (High-Performance-IO/capio#472) and PyCAPIO called libc for its own fallback
// (High-Performance-IO/PyCAPIO#16): keep it to the calls that they make, and add none for
// PyCAPIO's own use.
long pycapio::compat::linux_syscall(const long number, const long (&args)[6]) {
    const auto [a, b, c, d, e, f] = args;
    const int fd                  = static_cast<int>(a);
    switch (number) {
    // Descriptors
    case SYS_openat: {
        const auto path = real_path(pointer<const char>(b));
        return result(openat(fd, path.c_str(), static_cast<int>(c), static_cast<mode_t>(d)));
    }
    case SYS_close:
        return result(close(fd));
    case SYS_close_range:
        return close_range(static_cast<unsigned>(a), static_cast<unsigned>(b),
                           static_cast<unsigned>(c));
    case SYS_dup:
        return result(dup(fd));
    case SYS_dup3:
        return duplicate(fd, static_cast<int>(b), static_cast<int>(c));
    case SYS_fcntl:
        return result(fcntl(fd, static_cast<int>(b), c));
    case SYS_ioctl:
        return result(ioctl(fd, static_cast<unsigned long>(b), c));
    case SYS_lseek:
        return result(lseek(fd, b, static_cast<int>(c)));

    // Data
    case SYS_read:
        return result(read(fd, pointer<void>(b), c));
    case SYS_pread64:
        return result(pread(fd, pointer<void>(b), c, d));
    case SYS_readv:
        return result(readv(fd, pointer<const iovec>(b), static_cast<int>(c)));
    case SYS_preadv:
        return result(preadv(fd, pointer<const iovec>(b), static_cast<int>(c), d));
    case SYS_write:
        return result(write(fd, pointer<const void>(b), c));
    case SYS_pwrite64:
        return result(pwrite(fd, pointer<const void>(b), c, d));
    case SYS_writev:
        return result(writev(fd, pointer<const iovec>(b), static_cast<int>(c)));
    case SYS_ftruncate:
        return result(ftruncate(fd, b));
    case SYS_fsync:
    case SYS_fdatasync:
    case SYS_sync_file_range: // more than what is asked, which macOS cannot do
        return result(fsync(fd));
    case SYS_copy_file_range:
        return copy(fd, pointer<loff_t>(b), static_cast<int>(c), pointer<loff_t>(d), e);
    case SYS_sendfile:
        return copy(static_cast<int>(b), pointer<loff_t>(c), fd, nullptr, d);

    // Metadata
    case SYS_newfstatat:
        return result(
            file_status(fd, pointer<const char>(b), pointer<struct stat>(c), static_cast<int>(d)));
    case SYS_fstat:
        return result(fstat(fd, pointer<struct stat>(b)));
    case SYS_statx:
        return extended_status(fd, pointer<const char>(b), static_cast<int>(c),
                               pointer<struct statx>(e));
    case SYS_statfs:
        return result(statfs(pointer<const char>(a), pointer<struct statfs>(b)));
    case SYS_fstatfs:
        return result(fstatfs(fd, pointer<struct statfs>(b)));
    case SYS_faccessat:
        return result(faccessat(fd, pointer<const char>(b), static_cast<int>(c), 0));
    case SYS_fchmod:
        return result(fchmod(fd, static_cast<mode_t>(b)));
    case SYS_fchmodat:
        return result(fchmodat(fd, pointer<const char>(b), static_cast<mode_t>(c), 0));
    case SYS_fchown:
        return result(fchown(fd, static_cast<uid_t>(b), static_cast<gid_t>(c)));
    case SYS_fchownat:
        return result(fchownat(fd, pointer<const char>(b), static_cast<uid_t>(c),
                               static_cast<gid_t>(d), static_cast<int>(e) & AT_SYMLINK_NOFOLLOW));
    case SYS_getxattr:
    case SYS_lgetxattr:
        return result(getxattr(pointer<const char>(a), pointer<const char>(b), pointer<void>(c), d,
                               0, number == SYS_lgetxattr ? XATTR_NOFOLLOW : 0));
    case SYS_fgetxattr:
        return result(fgetxattr(fd, pointer<const char>(b), pointer<void>(c), d, 0, 0));
    case SYS_flistxattr:
        return result(flistxattr(fd, pointer<char>(b), c, 0));

    // Directories
    case SYS_mkdirat:
        return result(mkdirat(fd, pointer<const char>(b), static_cast<mode_t>(c)));
    case SYS_unlinkat:
        return result(unlinkat(fd, real_path(pointer<const char>(b)).c_str(), static_cast<int>(c)));
    case SYS_renameat2:
        return rename(fd, pointer<const char>(b), static_cast<int>(c), pointer<const char>(d),
                      static_cast<unsigned>(e));
    case SYS_readlinkat:
        return read_link(fd, pointer<const char>(b), pointer<char>(c), d);
    case SYS_getdents64:
        return directory_entries(fd, pointer<char>(b), c);
    case SYS_chdir:
        return result(chdir(pointer<const char>(a)));
    case SYS_fchdir:
        return result(fchdir(fd));
    case SYS_getcwd:
        return getcwd(pointer<char>(a), b) == nullptr
                   ? -errno
                   : static_cast<long>(std::strlen(pointer<char>(a))) + 1;

    // Process and memory
    case SYS_getpid:
    case SYS_gettid:
        return getpid();
    case SYS_exit_group:
        _exit(fd);
    case SYS_umask:
        return umask(static_cast<mode_t>(a));
    case SYS_execve:
        return result(
            execve(pointer<const char>(a), pointer<char *const>(b), pointer<char *const>(c)));
    case SYS_mmap:
        return result(reinterpret_cast<long>(mmap(pointer<void>(a), b, static_cast<int>(c),
                                                  static_cast<int>(d), static_cast<int>(e), f)));
    case SYS_munmap:
        return result(munmap(pointer<void>(a), b));
    default:
        return -ENOSYS;
    }
}
