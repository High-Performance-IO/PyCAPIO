#include "interface/macos.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>

#include <sys/mman.h>

#include "Platform.hpp"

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

/// CAPIO reads the link of /proc to know the path of a descriptor
long read_link(const int dirfd, const char *path, char *buffer, const size_t size) {
    int fd = -1;
    if (std::sscanf(path, "/proc/self/fd/%d", &fd) != 1) {
        return result(readlinkat(dirfd, path, buffer, size));
    }
    const auto name = Platform::descriptor_path(fd);
    if (!name) {
        return -errno;
    }
    const size_t length = std::min(name->size(), size);
    std::memcpy(buffer, name->data(), length);
    return static_cast<long>(length);
}

} // namespace

// Stands in for syscall_no_intercept, which CAPIO's handlers call with Linux numbers. Its cases are
// the calls that the handlers make, and no more: PyCAPIO calls libc itself, and Platform for the
// calls that only Linux has (High-Performance-IO/PyCAPIO#16). It goes away once the handlers call
// the kernel through a platform layer (High-Performance-IO/capio#472).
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
        return result(Platform::close_range(static_cast<unsigned>(a), static_cast<unsigned>(b),
                                            static_cast<unsigned>(c)));
    case SYS_dup:
        return result(dup(fd));
    case SYS_dup3:
        return result(Platform::dup3(fd, static_cast<int>(b), static_cast<int>(c)));
    case SYS_fcntl:
        return result(fcntl(fd, static_cast<int>(b), c));
    case SYS_lseek:
        return result(lseek(fd, b, static_cast<int>(c)));

    // Data
    case SYS_read:
        return result(read(fd, pointer<void>(b), c));
    case SYS_pread64:
        return result(pread(fd, pointer<void>(b), c, d));
    case SYS_write:
        return result(write(fd, pointer<const void>(b), c));
    case SYS_pwrite64:
        return result(pwrite(fd, pointer<const void>(b), c, d));
    case SYS_ftruncate:
        return result(ftruncate(fd, b));
    case SYS_fdatasync:
        return result(fsync(fd));

    // Metadata
    case SYS_newfstatat:
        return result(
            file_status(fd, pointer<const char>(b), pointer<struct stat>(c), static_cast<int>(d)));
    case SYS_fstat:
        return result(fstat(fd, pointer<struct stat>(b)));
    case SYS_statx:
        return result(Platform::statx(fd, pointer<const char>(b), static_cast<int>(c),
                                      static_cast<unsigned>(d), pointer<struct statx>(e)));
    case SYS_statfs:
        return result(statfs(pointer<const char>(a), pointer<struct statfs>(b)));
    case SYS_faccessat:
        return result(faccessat(fd, pointer<const char>(b), static_cast<int>(c), 0));

    // Directories
    case SYS_mkdirat:
        return result(mkdirat(fd, pointer<const char>(b), static_cast<mode_t>(c)));
    case SYS_unlinkat:
        return result(unlinkat(fd, real_path(pointer<const char>(b)).c_str(), static_cast<int>(c)));
    case SYS_renameat2:
        return result(Platform::renameat2(fd, pointer<const char>(b), static_cast<int>(c),
                                          pointer<const char>(d), static_cast<unsigned>(e)));
    case SYS_readlinkat:
        return read_link(fd, pointer<const char>(b), pointer<char>(c), d);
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
    case SYS_mmap:
        return result(reinterpret_cast<long>(mmap(pointer<void>(a), b, static_cast<int>(c),
                                                  static_cast<int>(d), static_cast<int>(e), f)));
    case SYS_munmap:
        return result(munmap(pointer<void>(a), b));
    default:
        return -ENOSYS;
    }
}
