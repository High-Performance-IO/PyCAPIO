#ifndef PYCAPIO_LIBCAPIO_HPP
#define PYCAPIO_LIBCAPIO_HPP

#include <cerrno>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "common/constants.hpp"

#include "CapioClient.hpp"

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

#pragma GCC visibility push(default)
/**
 * @brief A call that the variant in use does not support on CAPIO files, raised in Python as
 * @c NotImplementedError. It is visible because the libraries of the client throw it, and the
 * module catches it.
 */
class CapioUnsupportedError final : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};
#pragma GCC visibility pop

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
 * @param variant @c "memory" or @c "fs": where CAPIO files are. All the applications of a workflow
 * must use the same: the server refuses another one, and CAPIO then ends the process.
 * @return The PID of the server if this process started it, -1 otherwise.
 */
int libcapio_init(const std::filesystem::path &CAPIO_DIR    = ".",
                  const std::string &CAPIO_APP_NAME         = CAPIO_DEFAULT_APP_NAME,
                  const std::string &CAPIO_WORKFLOW_NAME    = CAPIO_DEFAULT_WORKFLOW_NAME,
                  const std::string &capio_server_exec_path = "capio_server",
                  const std::string &capio_cl_config        = "",
                  int await_server_timeout_seconds          = PYCAPIO_DEFAULT_SERVER_TIMEOUT,
                  const std::string &variant                = PYCAPIO_MEMORY_VARIANT);

/**
 * @brief Tell the server that this process is done, and optionally stop the server.
 * @param teardown_server When @c true, and this process started the server, also shut it down once
 * no PyCAPIO process uses it: now, or when the last of them disconnects.
 */
void libcapio_teardown(bool teardown_server = false);

/// @brief Whether CAPIO is initialised in this process.
bool libcapio_is_initialized();

/// @brief The variant this process uses, empty before the first initialisation.
std::string libcapio_variant();

/// @brief Whether CAPIO is initialised, and keeps its files in the memory of the server.
bool libcapio_in_memory();

/// @brief The resolved CAPIO directory.
std::filesystem::path libcapio_get_capio_dir();

/// @brief The CAPIO client of the process, @c nullptr while CAPIO is not initialised.
const CapioClient *libcapio_client();

/**
 * @brief Run a call through CAPIO, or through libc when CAPIO does not take it.
 *
 * What the hook of CAPIO's interception library does for an intercepted call: the handler of CAPIO
 * runs it or, when it returns @c CAPIO_TO_KERNEL, the kernel does. All the other functions of this
 * file are built on this one.
 *
 * @param capio Takes the client, and calls one of its handlers.
 * @param kernel Makes the same call with libc, or with Platform for a call that only Linux has:
 * it returns -1 and sets @c errno on error.
 * @return The result of the call, or the negated @c errno value on error.
 */
template <typename Capio, typename Kernel>
long libcapio_run(const Capio capio, const Kernel kernel) {
    if (const CapioClient *client = libcapio_client()) {
        if (const CapioClient::Result result = capio(*client)) {
            return *result;
        }
    }
    const long result = kernel();
    return result == -1 ? -errno : result;
}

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
 * @brief Open a file.
 * @param path File path.
 * @param flags POSIX open flags (see @c FILE_MODES on the Python side).
 * @param mode Permission bits applied when the file is created.
 * @param dirfd Directory a relative @p path starts from.
 * @return A file descriptor, or the negated @c errno value on error.
 */
int libcapio_open(const std::filesystem::path &path, int flags, mode_t mode = 0777,
                  int dirfd = AT_FDCWD);

/**
 * @brief Read up to @p size bytes from a file descriptor.
 * @return The number of bytes read, @c 0 at EOF, or the negated @c errno value on error.
 */
long libcapio_read(int fd, char *buf, size_t size);

/**
 * @brief Write @p size bytes to a file descriptor.
 * @return The number of bytes written, or the negated @c errno value on error.
 */
long libcapio_write(int fd, const char *buf, size_t size);

/**
 * @brief Close a file descriptor.
 * @return @c 0 on success, or the negated @c errno value on error.
 */
long libcapio_close(int fd);

/**
 * @brief Read directory entries, as @c getdents64 returns them.
 * @param fd Open directory descriptor.
 * @param buf Destination of the @c linux_dirent64 records.
 * @param size Size of @p buf.
 * @return The bytes read, @c 0 at the end of the directory, or the negated @c errno value.
 */
long libcapio_getdents(int fd, char *buf, size_t size);

/**
 * @brief Reposition the offset of a file descriptor.
 * @param fd Open file descriptor.
 * @param offset Byte offset relative to @p whence.
 * @param whence Reference point (@c SEEK_SET, @c SEEK_CUR, @c SEEK_END, ...).
 * @return The resulting absolute offset, or the negated @c errno value on error.
 */
long libcapio_lseek(int fd, long offset, int whence);

/**
 * @brief Operate on a file descriptor, with an integer argument.
 * @return What @c fcntl returns for @p cmd, or the negated @c errno value on error.
 */
long libcapio_fcntl(int fd, int cmd, long arg = 0);

/**
 * @brief The current directory, which may be a CAPIO one that the kernel does not know.
 * @param buf Destination of the path.
 * @param size Size of @p buf.
 * @return The length of the path with its terminator, or the negated @c errno value on error.
 */
long libcapio_getcwd(char *buf, size_t size);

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

/**
 * @brief Send the server the data still in the write cache.
 */
void libcapio_flush();

/**
 * @brief Make what was written to a file durable. A CAPIO file in memory is sent to the server.
 * @return @c 0 on success, or the negated @c errno value on error.
 */
long libcapio_fsync(int fd);

/// @brief Before a fork that is followed by libcapio_fork_parent() in the parent.
void libcapio_fork_prepare();

/// @brief In the parent, after a fork: give the child the descriptors it inherited.
/// @param child PID of the child, or a negative value if the fork failed.
void libcapio_fork_parent(int child);

/// @brief In the child of any fork: it becomes a new CAPIO client at its first call.
void libcapio_fork_child();

#endif // PYCAPIO_LIBCAPIO_HPP
