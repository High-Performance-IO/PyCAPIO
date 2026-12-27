#ifndef PYCAPIO_LIBCAPIO_HPP
#define PYCAPIO_LIBCAPIO_HPP

#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>

struct statfs;
struct statx;

#include "common/constants.hpp"

/**
 * @brief A failed CAPIO call, raised in Python as the matching subclass of @c OSError.
 */
class CapioOsError final : public std::exception {
    int _code;
    std::string _path;
    std::string _message;

  public:
    /// @brief Construct from an error code.
    /// @param code Positive @c errno value.
    /// @param path Path the call was about, empty if none.
    explicit CapioOsError(int code, std::string path = "");

    /// @brief The @c errno value.
    [[nodiscard]] int code() const noexcept;

    /// @brief The path the call was about, empty if none.
    [[nodiscard]] const std::string &path() const noexcept;

    /// @brief Description of the error code.
    [[nodiscard]] const char *what() const noexcept override;
};

/**
 * @brief A call that the variant in use does not support on CAPIO files, raised in Python as
 * @c NotImplementedError.
 */
class CapioUnsupportedError final : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

/**
 * @brief RAII guard that serialises CAPIO server startup across processes.
 *
 * On construction it acquires a per-workflow lock so that only one process
 * bootstraps the CAPIO server for a given workflow; the lock is released on
 * destruction. Evaluating the object in a boolean context reports whether this
 * process is the one responsible for starting the server.
 */
class StartupSemaphore final {
    int fp;                          ///< File descriptor backing the lock.
    const std::string lock_to_check; ///< Name of the workflow lock.

  public:
    /// @brief Acquire the startup lock for @p workflow_name.
    /// @param workflow_name Workflow whose startup is being guarded.
    explicit StartupSemaphore(const std::string &workflow_name);

    /// @brief Release the startup lock.
    ~StartupSemaphore();

    StartupSemaphore(const StartupSemaphore &)            = delete;
    StartupSemaphore &operator=(const StartupSemaphore &) = delete;

    /// @brief Report whether this process should start the CAPIO server.
    /// @return @c true if this process holds the right to bootstrap the server.
    explicit operator bool() const;
};

/// @brief Default time, in seconds, a server is given to become ready.
constexpr int PYCAPIO_DEFAULT_SERVER_TIMEOUT = 10;

/// @brief The variant that keeps CAPIO files in the memory of the server.
constexpr char PYCAPIO_MEMORY_VARIANT[] = "memory";

/// @brief The variant that keeps CAPIO files on the file system.
constexpr char PYCAPIO_FS_VARIANT[] = "fs";

/**
 * @brief Initialise CAPIO and start or attach to the CAPIO server.
 *
 * The CAPIO client reads its directory, workflow and application name once per process, so a
 * process that initialises CAPIO again must use the same ones. The environment variables
 * @c CAPIO_DIR, @c CAPIO_APP_NAME and @c CAPIO_WORKFLOW_NAME win over the arguments.
 *
 * @param CAPIO_DIR Root directory managed by CAPIO.
 * @param CAPIO_APP_NAME Logical application name reported to CAPIO.
 * @param CAPIO_WORKFLOW_NAME Logical workflow name reported to CAPIO.
 * @param capio_server_exec_path Path or name of the CAPIO server executable.
 * @param capio_cl_config Optional path to a CAPIO-CL configuration file.
 * @param await_server_timeout_seconds Seconds to wait for the server to be ready.
 * @param variant @c "memory" or @c "fs", which must be the variant of the module that pycapio
 * imported (see @c CAPIO_VARIANT), or empty for that one. All the applications of a workflow must
 * use the same: the server refuses another one, and CAPIO then ends the process.
 * @return The PID of the server if this process started it, -1 otherwise.
 */
int libcapio_init(const std::filesystem::path &CAPIO_DIR    = ".",
                  const std::string &CAPIO_APP_NAME         = CAPIO_DEFAULT_APP_NAME,
                  const std::string &CAPIO_WORKFLOW_NAME    = CAPIO_DEFAULT_WORKFLOW_NAME,
                  const std::string &capio_server_exec_path = "capio_server",
                  const std::string &capio_cl_config        = "",
                  int await_server_timeout_seconds          = PYCAPIO_DEFAULT_SERVER_TIMEOUT,
                  const std::string &variant                = "");

/**
 * @brief Tell the server that this process is done, and optionally stop the server.
 * @param teardown_server When @c true, and this process started the server, also shut it down once
 * no PyCAPIO process uses it: now, or when the last of them disconnects.
 */
void libcapio_teardown(bool teardown_server = false);

/// @brief Whether CAPIO is initialised in this process.
bool libcapio_is_initialized();

/// @brief The variant of this module: the one this process uses.
std::string libcapio_variant();

/// @brief Whether CAPIO is initialised, and keeps its files in the memory of the server.
bool libcapio_in_memory();

/// @brief The resolved CAPIO directory.
std::filesystem::path libcapio_get_capio_dir();

/**
 * @brief Whether CAPIO handles a path.
 * @param path Path to check.
 * @param dirfd Directory a relative @p path starts from, @c AT_FDCWD for the current one.
 */
bool libcapio_is_capio_path(const std::filesystem::path &path, int dirfd = AT_FDCWD);

/// @brief Whether @p fd is a descriptor of a CAPIO file.
bool libcapio_is_capio_fd(int fd);

/// @brief The path of the CAPIO file of @p fd.
std::string libcapio_fd_path(int fd);

/**
 * @brief The path to give to a CAPIO handler.
 *
 * CAPIO finds the path of a directory descriptor and the current directory with system calls it
 * expects to intercept. PyCAPIO does not intercept them, so it resolves a path of CAPIO first.
 *
 * @param path Path to resolve.
 * @param dirfd Directory a relative @p path starts from.
 * @return The absolute path if it is inside the CAPIO directory, @p path unchanged otherwise.
 */
std::string libcapio_resolve(const std::filesystem::path &path, int dirfd = AT_FDCWD);

/**
 * @name System calls
 *
 * One function for each system call that PyCAPIO makes through CAPIO. Each one runs the handler of
 * CAPIO, or the kernel when CAPIO does not take the call, as the hook of CAPIO's interception
 * library does, with the rules that PyCAPIO adds because it intercepts nothing: a path of CAPIO is
 * resolved first (see libcapio_resolve()). Each returns the result of its namesake in libc, or the
 * negated @c errno value on error. A path is relative to @p dirfd, by default the current
 * directory.
 * @{
 */

/**
 * @brief Open a file.
 * @param path File path.
 * @param flags O_* flags.
 * @param mode Permission bits applied when the file is created.
 * @param dirfd Directory a relative @p path starts from.
 * @return A file descriptor, or the negated @c errno value on error.
 */
int libcapio_open(const std::filesystem::path &path, int flags, mode_t mode = 0777,
                  int dirfd = AT_FDCWD);

/// @brief Close a descriptor. @return 0, or the negated @c errno value.
long libcapio_close(int fd);

/// @brief Close the descriptors from @p first to @p last, both included, or make them
/// close-on-exec with @c CLOSE_RANGE_CLOEXEC in @p flags. @return 0, or the negated @c errno value.
long libcapio_close_range(unsigned first, unsigned last, unsigned flags);

/// @brief Duplicate a descriptor. @return The new descriptor, or the negated @c errno value.
long libcapio_dup(int fd);

/**
 * @brief Duplicate a descriptor onto another one, as @c os.dup2 does.
 * @param fd Descriptor to duplicate.
 * @param fd2 Descriptor to duplicate it onto: @p fd itself only checks that it is open.
 * @param inheritable Whether @p fd2 stays open across an exec.
 * @return @p fd2, or the negated @c errno value.
 */
long libcapio_dup2(int fd, int fd2, bool inheritable);

/// @brief Operate on a descriptor, with an integer argument.
/// @return What @c fcntl returns for @p cmd, or the negated @c errno value.
long libcapio_fcntl(int fd, int cmd, long arg = 0);

/// @brief Control a device, with an integer argument.
/// @return What @c ioctl returns for @p request, or the negated @c errno value.
long libcapio_ioctl(int fd, unsigned long request, long arg = 0);

/// @brief Move the offset of a descriptor. @return The new offset, or the negated @c errno value.
long libcapio_lseek(int fd, long offset, int whence);

/// @brief Read up to @p size bytes. @return The bytes read, @c 0 at the end of the file, or the
/// negated @c errno value.
long libcapio_read(int fd, char *buf, size_t size);

/// @brief Read up to @p size bytes at @p offset, which the descriptor keeps.
/// @return The bytes read, or the negated @c errno value.
long libcapio_pread(int fd, char *buf, size_t size, long offset);

/// @brief Read into @p count buffers. @return The bytes read, or the negated @c errno value.
long libcapio_readv(int fd, const iovec *vectors, int count);

/// @brief Read into @p count buffers at @p offset.
/// @return The bytes read, or the negated @c errno value.
long libcapio_preadv(int fd, const iovec *vectors, int count, long offset);

/// @brief Write @p size bytes. @return The bytes written, or the negated @c errno value.
long libcapio_write(int fd, const char *buf, size_t size);

/// @brief Write @p count buffers. @return The bytes written, or the negated @c errno value.
long libcapio_writev(int fd, const iovec *vectors, int count);

/// @brief Send the server the data still in the write cache.
void libcapio_flush();

/// @brief Make what was written to a file durable. A CAPIO file in memory is sent to the server.
/// @return @c 0, or the negated @c errno value.
long libcapio_fsync(int fd);

/// @brief Sync @p count bytes of a file from @p offset. @return @c 0, or the negated @c errno
/// value.
long libcapio_sync_file_range(int fd, long offset, long count, unsigned flags);

/**
 * @brief Copy bytes from a file to another.
 * @param src Descriptor to copy from.
 * @param src_offset Where to copy from, moved past the bytes copied, or @c nullptr for the offset
 * of @p src.
 * @param dst Descriptor to copy to.
 * @param dst_offset Where to copy to, the same way.
 * @param count Bytes to copy at most.
 * @return The bytes copied, or the negated @c errno value.
 */
long libcapio_copy_file_range(int src, loff_t *src_offset, int dst, loff_t *dst_offset,
                              size_t count);

/// @brief Copy up to @p count bytes from @p in_fd, at @p offset or at its offset if it is
/// @c nullptr, to @p out_fd. @return The bytes copied, or the negated @c errno value.
long libcapio_sendfile(int out_fd, int in_fd, loff_t *offset, size_t count);

/// @brief Move up to @p count bytes between descriptors, one of which is a pipe, as
/// libcapio_copy_file_range() does. @return The bytes moved, or the negated @c errno value.
long libcapio_splice(int src, loff_t *src_offset, int dst, loff_t *dst_offset, size_t count,
                     unsigned flags);

/**
 * @brief Retrieve the metadata of a path.
 * @param path Path to stat.
 * @param statbuf Output parameter that receives the file metadata.
 * @param flags @c AT_SYMLINK_NOFOLLOW to not follow symbolic links.
 * @param dirfd Directory a relative @p path starts from.
 * @return @c 0 on success, or the negated @c errno value on error.
 */
long libcapio_stat(const std::filesystem::path &path, struct stat *statbuf, int flags = 0,
                   int dirfd = AT_FDCWD);

/// @brief The metadata of a descriptor. @return @c 0, or the negated @c errno value.
long libcapio_fstat(int fd, struct stat *statbuf);

/**
 * @brief The extended metadata of a path.
 * @param path Path to look at.
 * @param flags AT_* flags.
 * @param mask STATX_* fields wanted.
 * @param statxbuf Where the metadata goes.
 * @param dirfd Directory a relative @p path starts from.
 * @return @c 0, or the negated @c errno value.
 */
long libcapio_statx(const std::filesystem::path &path, int flags, unsigned mask,
                    struct statx *statxbuf, int dirfd = AT_FDCWD);

/// @brief The metadata of the file system of a descriptor.
/// @return @c 0, or the negated @c errno value.
long libcapio_fstatfs(int fd, struct statfs *statfsbuf);

/// @brief Whether a path can be accessed with @p mode (F_OK, or R_OK, W_OK and X_OK).
/// @return @c 0 if it can, or the negated @c errno value.
long libcapio_access(const std::filesystem::path &path, int mode, int dirfd = AT_FDCWD);

/// @brief Change the permissions of a path. @return @c 0, or the negated @c errno value.
long libcapio_chmod(const std::filesystem::path &path, mode_t mode, int dirfd = AT_FDCWD);

/// @brief Change the permissions of a descriptor. @return @c 0, or the negated @c errno value.
long libcapio_fchmod(int fd, mode_t mode);

/// @brief Change the owner of a path: -1 leaves an owner as it is. @p flags is
/// @c AT_SYMLINK_NOFOLLOW or 0. @return @c 0, or the negated @c errno value.
long libcapio_chown(const std::filesystem::path &path, uid_t uid, gid_t gid, int flags = 0,
                    int dirfd = AT_FDCWD);

/// @brief Change the owner of a descriptor. @return @c 0, or the negated @c errno value.
long libcapio_fchown(int fd, uid_t uid, gid_t gid);

/// @brief The value of the extended attribute @p name of a path, in @p value of @p size bytes.
/// @return Its length, or the negated @c errno value.
long libcapio_getxattr(const std::filesystem::path &path, const char *name, void *value,
                       size_t size, bool follow_symlinks = true);

/// @brief The value of the extended attribute @p name of a descriptor.
/// @return Its length, or the negated @c errno value.
long libcapio_fgetxattr(int fd, const char *name, void *value, size_t size);

/// @brief The names of the extended attributes of a descriptor, each terminated, in @p names.
/// @return Their length, or the negated @c errno value.
long libcapio_flistxattr(int fd, char *names, size_t size);

/// @brief Create a directory. @return @c 0, or the negated @c errno value.
long libcapio_mkdir(const std::filesystem::path &path, mode_t mode = 0777, int dirfd = AT_FDCWD);

/**
 * @brief Remove a file, or a directory with @c AT_REMOVEDIR in @p flags.
 *
 * The CAPIO directory itself is not removed: CAPIO would end the process.
 *
 * @return @c 0, or the negated @c errno value: @c EBUSY or @c EISDIR for the CAPIO directory.
 */
long libcapio_unlink(const std::filesystem::path &path, int flags = 0, int dirfd = AT_FDCWD);

/**
 * @brief Rename a file or a directory.
 *
 * In the memory variant the files of CAPIO are on another file system than the others.
 *
 * @param src Path to rename.
 * @param dst Its new name.
 * @param flags RENAME_* flags.
 * @param src_dirfd Directory a relative @p src starts from.
 * @param dst_dirfd Directory a relative @p dst starts from.
 * @return @c 0, or the negated @c errno value: @c EXDEV across the files in memory.
 */
long libcapio_rename(const std::filesystem::path &src, const std::filesystem::path &dst,
                     unsigned flags = 0, int src_dirfd = AT_FDCWD, int dst_dirfd = AT_FDCWD);

/**
 * @brief Read directory entries, as @c getdents64 returns them.
 * @param fd Open directory descriptor.
 * @param buf Destination of the @c linux_dirent64 records.
 * @param size Size of @p buf.
 * @return The bytes read, @c 0 at the end of the directory, or the negated @c errno value.
 */
long libcapio_getdents(int fd, char *buf, size_t size);

/// @brief Change the current directory, which may be a CAPIO one that the kernel does not know.
/// @return @c 0, or the negated @c errno value.
long libcapio_chdir(const std::filesystem::path &path);

/// @brief Change the current directory to the one of a descriptor.
/// @return @c 0, or the negated @c errno value.
long libcapio_fchdir(int fd);

/**
 * @brief The current directory, which may be a CAPIO one that the kernel does not know.
 * @param buf Destination of the path.
 * @param size Size of @p buf.
 * @return The length of the path with its terminator, or the negated @c errno value on error.
 */
long libcapio_getcwd(char *buf, size_t size);

/// @brief Set the umask. @return The previous one.
long libcapio_umask(mode_t mask);

/// @brief Replace the program: one that uses CAPIO too inherits the CAPIO descriptors.
/// @return The negated @c errno value: it returns only if it fails.
long libcapio_execve(const char *path, char *const argv[], char *const envp[]);

/// @}

/// @brief Before a fork that is followed by libcapio_fork_parent() in the parent.
void libcapio_fork_prepare();

/// @brief In the parent, after a fork: give the child the descriptors it inherited.
/// @param child PID of the child, or a negative value if the fork failed.
void libcapio_fork_parent(int child);

/// @brief In the child of any fork: it becomes a new CAPIO client at its first call.
void libcapio_fork_child();

#endif // PYCAPIO_LIBCAPIO_HPP
