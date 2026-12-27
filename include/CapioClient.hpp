#ifndef PYCAPIO_CAPIO_CLIENT_HPP
#define PYCAPIO_CAPIO_CLIENT_HPP

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/uio.h>

#include "common/dirent.hpp"

/**
 * @brief One variant of the CAPIO client.
 *
 * CAPIO builds its client twice from the same sources, for files in the memory of the server and
 * for files on the file system. PyCAPIO does the same: each variant is a library of its own, next
 * to the Python module, and a process loads the one it uses (see libcapio_init()).
 *
 * src/client/CapioClient.cpp implements it. The functions may be called from any thread.
 */
struct CapioClient {
    /// @brief What a handler returns: see the handlers below
    using Result = std::optional<long>;

    /// @brief Whether CAPIO files are in the memory of the server
    bool in_memory;

    /// @brief Become a client of the server, which must be ready. CAPIO reads its names from the
    /// environment
    void (*connect)();

    /// @brief Tell the server that this process is done
    /// @return the thread id the server knew this process by, or -1 if it was not a client
    long (*disconnect)();

    /// @brief Free the client that disconnect() ended, and its queues: the server uses them until
    /// it has removed that of its replies
    void (*release)();

    /**
     * @name CAPIO's handlers
     *
     * The handlers of CAPIO's posix component that PyCAPIO runs, with their own arguments. Each
     * returns the result of the call, or the negated @c errno value, or nothing when CAPIO does
     * not take the call and the kernel must run it: see libcapio_run(). They return nothing while
     * the process is not a client.
     *
     * The threads of the process share one CAPIO client, as they share their descriptors: one call
     * at a time talks to the server.
     * @{
     */
    Result (*openat)(int dirfd, const char *path, int flags, mode_t mode);
    Result (*close)(int fd);
    Result (*close_range)(unsigned first, unsigned last, unsigned flags);
    Result (*dup)(int fd);
    Result (*dup3)(int fd, int fd2, int flags);
    Result (*fcntl)(int fd, int cmd, long arg);
    Result (*ioctl)(int fd, unsigned long request, long arg);
    Result (*lseek)(int fd, off_t offset, int whence);

    Result (*read)(int fd, void *buffer, size_t count);
    Result (*pread)(int fd, size_t count, off_t offset);
    Result (*readv)(int fd, const iovec *vectors, int count);
    Result (*preadv)(int fd, const iovec *vectors, int count, off_t offset);
    Result (*write)(int fd, const void *buffer, size_t count);
    Result (*writev)(int fd, const iovec *vectors, int count);
    Result (*sync_file_range)(int fd);
    Result (*copy_file_range)(int in, loff_t *in_offset, int out, loff_t *out_offset, size_t count,
                              unsigned flags);
    Result (*sendfile)(int out, int in, const loff_t *offset, size_t count);
    Result (*splice)(int in, const loff_t *in_offset, int out, size_t count);

    Result (*fstatat)(int dirfd, const char *path, struct stat *info, int flags);
    Result (*fstat)(int fd, struct stat *info);
    Result (*statx)(int dirfd, const char *path, int flags, unsigned mask, struct statx *info);
    Result (*fstatfs)(int fd, struct statfs *info);
    Result (*faccessat)(int dirfd, const char *path, mode_t mode);
    Result (*fchmodat)(int dirfd, const char *path, mode_t mode);
    Result (*fchmod)(int fd, mode_t mode);
    Result (*fchownat)(int dirfd, const char *path, uid_t uid, gid_t gid, int flags);
    Result (*fchown)(int fd, uid_t uid, gid_t gid);
    Result (*getxattr)(const char *path, bool follow_symlinks);
    Result (*fgetxattr)(int fd, const char *name);
    Result (*flistxattr)(int fd);

    Result (*mkdirat)(int dirfd, const char *path, mode_t mode);
    Result (*unlinkat)(int dirfd, const char *path, int flags);
    Result (*renameat2)(int from_dir, const char *from, int to_dir, const char *to, unsigned flags);
    Result (*getdents64)(int fd, linux_dirent64 *buffer, size_t size);
    Result (*chdir)(const char *path);
    Result (*fchdir)(int fd);
    Result (*getcwd)(char *buffer, size_t size);

    Result (*umask)(mode_t mask);
    Result (*execve)();
    /// @}

    /// @brief The resolved CAPIO directory
    const std::filesystem::path &(*capio_dir)();

    /// @brief The absolute path of a path if CAPIO handles it, nothing otherwise
    std::optional<std::string> (*capio_path)(const std::filesystem::path &path, int dirfd);

    /// @brief The path of the CAPIO file of a descriptor, nothing if it is not one
    std::optional<std::string> (*fd_path)(int fd);

    void (*flush)();                ///< See libcapio_flush()
    void (*fork_prepare)();         ///< See libcapio_fork_prepare()
    void (*fork_parent)(int child); ///< See libcapio_fork_parent()
    void (*fork_child)();           ///< See libcapio_fork_child()
};

/// @brief Name of the function of a client library that returns its CapioClient
constexpr char PYCAPIO_CLIENT_SYMBOL[] = "pycapio_client";

/// @brief Type of that function
using CapioClientGetter = const CapioClient *(*) ();

#endif // PYCAPIO_CAPIO_CLIENT_HPP
