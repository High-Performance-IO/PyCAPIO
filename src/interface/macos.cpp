/*
 * The Kernel of CAPIO's posix component on macOS, which CAPIO's src/kernel.cpp makes with the
 * system calls of Linux. PyCAPIO compiles this file in place of that one: see CMakeLists.txt.
 *
 * The calls of libc are qualified with ::, since the members have the same names. On macOS,
 * common/platform.hpp renames some of them (mmap, munmap, ftruncate) to its own functions, and the
 * members with them.
 */
#include "interface/macos.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>

#include <sys/mman.h>
#include <sys/mount.h>

#include "common/constants.hpp"
#include "utils/kernel.hpp"

namespace {

/// The result of a call of libc, as the members of Kernel return it
long result(const long value) { return value == -1 ? -errno : value; }

/// The directory that stands for /dev/shm: private to the user, and emptied at the restart
const std::string &shm_directory() {
    static const std::string directory = [] {
        char path[PATH_MAX]{};
        const size_t length = confstr(_CS_DARWIN_USER_TEMP_DIR, path, sizeof(path));
        return std::string(length > 0 && length <= sizeof(path) ? path : "/tmp/");
    }();
    return directory;
}

/// CAPIO keeps in /dev/shm the descriptors of a program that execs another one
std::string real_path(const char *path) {
    constexpr char SHM[] = "/dev/shm/";
    return std::strncmp(path, SHM, sizeof(SHM) - 1) == 0
               ? shm_directory() + (path + sizeof(SHM) - 1)
               : path;
}

} // namespace

// Kernel is declared and documented in CAPIO (capio/posix/utils/kernel.hpp), which Doxygen does not
// read here: its members are left out of PyCAPIO's documentation
/// @cond
long Kernel::openAt(const int dirfd, const char *path, const int flags, const mode_t mode) {
    return result(::openat(dirfd, real_path(path).c_str(), flags, mode));
}

long Kernel::close(const int fd) { return result(::close(fd)); }

long Kernel::closeRange(const unsigned first, const unsigned last, const unsigned flags) {
    if (first > last) {
        return -EINVAL;
    }
    const auto end = std::min<long>(last, getdtablesize() - 1L);
    for (long fd = first; fd <= end; ++fd) {
        if ((flags & CLOSE_RANGE_CLOEXEC) != 0) {
            ::fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
        } else {
            ::close(static_cast<int>(fd));
        }
    }
    return 0;
}

long Kernel::dup(const int fd) { return result(::dup(fd)); }

long Kernel::dup2(const int fd, const int fd2) { return result(::dup2(fd, fd2)); }

long Kernel::dup3(const int fd, const int fd2, const int flags) {
    if (fd == fd2) {
        return -EINVAL;
    }
    if (::dup2(fd, fd2) == -1) {
        return -errno;
    }
    if ((flags & O_CLOEXEC) != 0) {
        ::fcntl(fd2, F_SETFD, FD_CLOEXEC);
    }
    return fd2;
}

long Kernel::fcntl(const int fd, const int cmd, const long arg) {
    return result(::fcntl(fd, cmd, arg));
}

long Kernel::lseek(const int fd, const off64_t offset, const int whence) {
    return result(::lseek(fd, offset, whence));
}

long Kernel::read(const int fd, void *buffer, const size_t count) {
    return result(::read(fd, buffer, count));
}

long Kernel::write(const int fd, const void *buffer, const size_t count) {
    return result(::write(fd, buffer, count));
}

long Kernel::pread(const int fd, void *buffer, const size_t count, const off64_t offset) {
    return result(::pread(fd, buffer, count, offset));
}

long Kernel::pwrite(const int fd, const void *buffer, const size_t count, const off64_t offset) {
    return result(::pwrite(fd, buffer, count, offset));
}

long Kernel::ftruncate(const int fd, const off64_t length) {
    return result(::ftruncate(fd, length));
}

long Kernel::fdatasync(const int fd) {
    return result(::fsync(fd)); // more than what is asked, which macOS cannot do
}

long Kernel::fstat(const int fd, struct stat *info) { return result(::fstat(fd, info)); }

long Kernel::fstatAt(const int dirfd, const char *path, struct stat *info, const int flags) {
    if (path == nullptr || (path[0] == '\0' && (flags & AT_EMPTY_PATH) != 0)) {
        return result(dirfd == AT_FDCWD ? ::stat(".", info) : ::fstat(dirfd, info));
    }
    return result(::fstatat(dirfd, path, info, flags & AT_SYMLINK_NOFOLLOW));
}

long Kernel::statx(const int dirfd, const char *path, const int flags, unsigned, struct statx *to) {
    struct stat info{};
    if (const long error = fstatAt(dirfd, path, &info, flags); error != 0) {
        return error;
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

long Kernel::statfs(const char *path, struct statfs *info) { return result(::statfs(path, info)); }

long Kernel::faccessAt(const int dirfd, const char *path, const int mode) {
    return result(::faccessat(dirfd, path, mode, 0));
}

long Kernel::mkdirAt(const int dirfd, const char *path, const mode_t mode) {
    return result(::mkdirat(dirfd, path, mode));
}

long Kernel::unlinkAt(const int dirfd, const char *path, const int flags) {
    return result(::unlinkat(dirfd, real_path(path).c_str(), flags));
}

long Kernel::renameAt2(const int olddirfd, const char *oldpath, const int newdirfd,
                       const char *newpath, const unsigned flags) {
    unsigned options = 0;
    if ((flags & RENAME_NOREPLACE) != 0) {
        options |= RENAME_EXCL;
    }
    if ((flags & RENAME_EXCHANGE) != 0) {
        options |= RENAME_SWAP;
    }
    return result(options == 0 ? ::renameat(olddirfd, oldpath, newdirfd, newpath)
                               : ::renameatx_np(olddirfd, oldpath, newdirfd, newpath, options));
}

long Kernel::readlinkAt(const int dirfd, const char *path, char *buffer, const size_t size) {
    // CAPIO reads the link of /proc to know the path of a descriptor
    int fd = -1;
    if (std::sscanf(path, "/proc/self/fd/%d", &fd) != 1) {
        return result(::readlinkat(dirfd, path, buffer, size));
    }
    char name[MAXPATHLEN]{};
    if (::fcntl(fd, F_GETPATH, name) == -1) {
        return -errno;
    }
    const size_t length = std::min(std::strlen(name), size);
    std::memcpy(buffer, name, length);
    return static_cast<long>(length);
}

long Kernel::chdir(const char *path) { return result(::chdir(path)); }

long Kernel::fchdir(const int fd) { return result(::fchdir(fd)); }

long Kernel::getcwd(char *buffer, const size_t size) {
    // As the system call: the length of the path with its terminator
    return ::getcwd(buffer, size) == nullptr ? -errno : static_cast<long>(std::strlen(buffer)) + 1;
}

long Kernel::mmap(void *address, const size_t length, const int protection, const int flags,
                  const int fd, const off64_t offset) {
    return result(reinterpret_cast<long>(::mmap(address, length, protection, flags, fd, offset)));
}

long Kernel::munmap(void *address, const size_t length) {
    return result(::munmap(address, length));
}

long Kernel::getpid() { return ::getpid(); }

long Kernel::getppid() { return ::getppid(); }

// The id of the process. PyCAPIO has one CAPIO client for each process, and on Linux the id of its
// main thread is that of the process, on which CAPIO relies when a process forks: macOS gives them
// different ids
long Kernel::gettid() { return ::getpid(); }

long Kernel::fork() { return result(::fork()); }

long Kernel::umask(const mode_t mask) { return ::umask(mask); }

long Kernel::exitGroup(const int status) { ::_exit(status); }
/// @endcond
