#include "libcapio.hpp"

#include <atomic>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common/platform.hpp"

#include "CapioClient.hpp"

#include "Platform.hpp"
#include "PyCapioException.hpp"
#include "handlers/capio_close.hpp"
#include "handlers/capio_copy.hpp"
#include "handlers/capio_descriptor.hpp"
#include "handlers/capio_directory.hpp"
#include "handlers/capio_metadata.hpp"
#include "handlers/capio_open.hpp"
#include "handlers/capio_process.hpp"
#include "handlers/capio_read.hpp"
#include "handlers/capio_seek.hpp"
#include "handlers/capio_stat.hpp"
#include "handlers/capio_write.hpp"
#include "utils/common.hpp"
#include "utils/kernel.hpp"
#include "utils/types.hpp"

namespace {

/// The variant of this module, which pycapio imported for CAPIO_VARIANT
constexpr const char *VARIANT =
    capio_client::in_memory ? PYCAPIO_MEMORY_VARIANT : PYCAPIO_FS_VARIANT;

/// The result of a call of libc, as the kernel gives it: the negated errno on error
long libc(const long value) { return value == -1 ? -errno : value; }

/**
 * Run a call through CAPIO, or through the kernel when CAPIO does not take it: what the hook of
 * CAPIO's interception library does for an intercepted call.
 *
 * @param handler Calls the handler of CAPIO.
 * @param kernel Makes the same call: with Kernel, or libc() of a call of libc or of Platform.
 * @return The result of the call, or the negated errno value on error.
 */
template <typename Handler, typename Call> long run(const Handler handler, const Call kernel) {
    if (const auto lock = capio_client::enter()) {
        try {
            if (const CPResult_t result = handler()) {
                return *result;
            }
        } catch (const CapioUnimplementedException &error) {
            throw CapioUnsupportedError(error.what());
        }
    }
    return kernel();
}

/// The size of a shared memory object, or -1 if it does not exist
off_t shm_size(const std::string &name) {
    const int fd = shm_open(name.c_str(), O_RDONLY, 0);
    if (fd == -1) {
        return errno == ENOENT ? -1 : 0;
    }
    struct stat info{};
    const int result = fstat(fd, &info);
    close(fd);
    return result == 0 ? info.st_size : 0;
}

/// Whether the shared memory object @p name exists
bool shm_exists(const std::string &name) { return shm_size(name) >= 0; }

/// Whether the shared memory object @p name exists and has its size
bool shm_ready(const std::string &name) { return shm_size(name) > 0; }

/// Whether a workflow has a server: its shared memory, unless a server that has ended left it
bool server_exists(const std::string &workflow) {
    return shm_exists(workflow) && !Platform::left_by_ended_process(workflow);
}

std::atomic<bool> initialized = false;
pid_t capio_server_id         = -1; ///< PID of the server, if this process started it

/// Protects the initialisation. Replaced in the child of a fork, where its owner may not exist
auto init_mutex = std::make_unique<std::mutex>();

/// The names CAPIO read from the environment, once for the whole process
struct Identity {
    std::string dir, app, workflow, variant;
    bool operator==(const Identity &other) const {
        return dir == other.dir && app == other.app && workflow == other.workflow &&
               variant == other.variant;
    }
};
std::optional<Identity> identity;
std::optional<Identity> given_identity; ///< The arguments of the first libcapio_init

std::string log_preamble(const std::string &app) {
    char host_name[HOST_NAME_MAX + 1]{};
    gethostname(host_name, HOST_NAME_MAX);
    return "[[LIBCAPIO::" + std::string(host_name) + "::" + app + "::" + std::to_string(getpid()) +
           "]] ";
}

/// The environment variable @p name, set to @p fallback first if it is unset
std::string environment(const char *name, const std::string &fallback) {
    setenv(name, fallback.c_str(), 0);
    return std::getenv(name);
}

/// Poll @p condition for up to @p timeout. @return whether it became true
template <typename Condition>
bool wait_until(const std::chrono::milliseconds timeout, Condition condition) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

/// @return whether the server this process started has exited. It is reaped
bool server_exited() {
    if (capio_server_id <= 0) {
        return false;
    }
    const pid_t res = waitpid(capio_server_id, nullptr, WNOHANG);
    return res == capio_server_id || (res < 0 && errno == ECHILD);
}

/**
 * @brief The PyCAPIO processes that use the server of a workflow.
 *
 * Each of them holds a shared lock on a file, which the kernel releases however the process ends.
 * The process that started the server writes in it that the server can stop, and the last one to
 * leave stops it: the others may still be working when the first one ends.
 */
class Clients {
    std::string _file;
    int _fd = -1;

    enum class Outcome { locked, removed, failed };

    /// Lock the file, unless another process removed it in the meantime
    Outcome lock(const int flags, const int operation) {
        _fd = open(_file.c_str(), flags | O_RDWR | O_CLOEXEC, S_IRUSR | S_IWUSR);
        if (_fd == -1) {
            return Outcome::failed;
        }
        int result;
        do {
            result = flock(_fd, operation);
        } while (result == -1 && errno == EINTR);
        struct stat locked{}, current{};
        if (result == 0 && fstat(_fd, &locked) == 0 && stat(_file.c_str(), &current) == 0 &&
            locked.st_ino == current.st_ino) {
            return Outcome::locked;
        }
        unlock();
        return result == 0 ? Outcome::removed : Outcome::failed;
    }

    void unlock() {
        if (_fd != -1) {
            close(_fd);
            _fd = -1;
        }
    }

  public:
    void join(const std::string &workflow) {
        unlock();
        _file = Platform::shared_file(workflow + "_pycapio_clients");
        // It waits for a process that is stopping the server. If it fails, this process stops only
        // the server that it started
        while (lock(O_CREAT, LOCK_SH) == Outcome::removed) {
        }
    }

    /// The child of a fork shares the lock of its parent: give it one of its own
    void join_again() {
        if (_fd != -1) {
            const int inherited = std::exchange(_fd, -1);
            while (lock(O_CREAT, LOCK_SH) == Outcome::removed) {
            }
            close(inherited);
        }
    }

    /// @param server The server to stop when nobody uses it, or -1 to leave that as it is
    void leave(const pid_t server) {
        if (_fd == -1) {
            if (server > 0) {
                stop(server, Platform::start_time(server));
            }
            return;
        }
        if (server > 0) {
            const std::string record = std::to_string(server) + " " + Platform::start_time(server);
            if (ftruncate(_fd, 0) != 0 ||
                pwrite(_fd, record.data(), record.size(), 0) != static_cast<long>(record.size())) {
                stop(server, Platform::start_time(server));
            }
        }
        unlock();
        if (lock(0, LOCK_EX | LOCK_NB) != Outcome::locked) {
            return; // another process is using the server, and will do this
        }
        std::ifstream record(_file);
        pid_t pid = -1;
        std::string started;
        if (!(record >> pid >> started) || stop(pid, started)) {
            unlink(_file.c_str());
        }
        unlock();
    }

    /// Stop the process @p pid that started at @p started. @return whether it ended
    static bool stop(const pid_t pid, const std::string &started) {
        if (started.empty() || Platform::start_time(pid) != started) {
            return true;
        }
        kill(pid, SIGTERM);
        return wait_until(std::chrono::seconds(20),
                          [&] { return Platform::start_time(pid) != started; });
    }
} clients;

std::string find_executable(const std::string &name) {
    if (name.find('/') == std::string::npos) {
        const char *path = std::getenv("PATH");
        std::stringstream directories(path != nullptr ? path : "");
        for (std::string directory; std::getline(directories, directory, ':');) {
            const auto candidate = std::filesystem::path(directory) / name;
            if (access(candidate.c_str(), X_OK) == 0) {
                return candidate;
            }
        }
    } else if (access(name.c_str(), X_OK) == 0) {
        return name;
    }
    throw PyCapioException("Could not locate the capio_server executable: " + name);
}

pid_t spawn_server(const std::string &exec_path, const std::string &capio_cl_config) {
    // The server reads the workflow name from CAPIO_WORKFLOW_NAME, set by libcapio_init
    std::vector<std::string> arguments{find_executable(exec_path), "-o",
                                       "capio.backend.selected=none"};
    if (!capio_cl_config.empty()) {
        arguments.insert(arguments.end(), {"-o", "capiocl.config_path=" + capio_cl_config});
    }
    std::vector<char *> argv;
    for (auto &argument : arguments) {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    pid_t pid = -1;
    if (const int error = posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
        error != 0) {
        throw PyCapioException("Could not start " + arguments[0] + ": " + std::strerror(error));
    }
    return pid;
}

void start_or_attach_server(const std::string &workflow, const std::string &app,
                            const std::string &exec_path, const std::string &capio_cl_config,
                            const int timeout_seconds) {
    const std::string requests = workflow + "_" + SHM_COMM_CHAN_NAME;
    const StartupSemaphore boot_lock(workflow);
    if (boot_lock && !server_exists(workflow)) {
        Platform::remove_stale_queue(requests);
        capio_server_id = spawn_server(exec_path, capio_cl_config);
        std::cout << log_preamble(app) << "Started CAPIO server with PID: " << capio_server_id
                  << std::endl;
    }
    // The server makes the queue of the requests last: a client that starts before it would wait
    // forever for an answer
    bool exited      = false;
    const bool ready = wait_until(std::chrono::seconds(timeout_seconds), [&] {
        exited = server_exited();
        return exited || (server_exists(workflow) && shm_ready(requests));
    });
    if (exited) {
        capio_server_id = -1;
        throw PyCapioException("The CAPIO server exited while starting");
    }
    if (!ready) {
        if (capio_server_id > 0) {
            kill(capio_server_id, SIGTERM);
            waitpid(capio_server_id, nullptr, 0);
            capio_server_id = -1;
        }
        throw PyCapioException("The CAPIO server of workflow " + workflow + " is not ready after " +
                               std::to_string(timeout_seconds) + " seconds");
    }
}

} // namespace

// -----------------------------------------------------------------------------
// CapioOsError and StartupSemaphore
// -----------------------------------------------------------------------------

CapioOsError::CapioOsError(const int code, std::string path)
    : _code(code), _path(std::move(path)), _message(std::strerror(code)) {}

int CapioOsError::code() const noexcept { return _code; }

const std::string &CapioOsError::path() const noexcept { return _path; }

const char *CapioOsError::what() const noexcept { return _message.c_str(); }

StartupSemaphore::StartupSemaphore(const std::string &workflow_name)
    : lock_to_check(workflow_name + ".lock") {
    fp = shm_open(lock_to_check.c_str(), O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
}

StartupSemaphore::~StartupSemaphore() {
    if (fp != -1) {
        close(fp);
        shm_unlink(lock_to_check.c_str());
    }
}

StartupSemaphore::operator bool() const { return fp != -1; }

// -----------------------------------------------------------------------------
// Lifecycle
// -----------------------------------------------------------------------------

int libcapio_init(const std::filesystem::path &CAPIO_DIR, const std::string &CAPIO_APP_NAME,
                  const std::string &CAPIO_WORKFLOW_NAME, const std::string &capio_server_exec_path,
                  const std::string &capio_cl_config, const int await_server_timeout_seconds,
                  const std::string &variant) {
    const std::lock_guard lock(*init_mutex);
    if (!variant.empty() && variant != PYCAPIO_MEMORY_VARIANT && variant != PYCAPIO_FS_VARIANT) {
        throw PyCapioException("Unknown CAPIO variant '" + variant + "': use '" +
                               PYCAPIO_MEMORY_VARIANT + "' or '" + PYCAPIO_FS_VARIANT + "'");
    }
    if (!variant.empty() && variant != VARIANT) {
        throw PyCapioException(std::string("This process uses the ") + VARIANT +
                               " variant of CAPIO: set CAPIO_VARIANT=" + variant +
                               " before PyCAPIO is imported to use the " + variant + " one");
    }
    if (initialized) {
        return capio_server_id;
    }

    const Identity given{std::filesystem::absolute(CAPIO_DIR).string(), CAPIO_APP_NAME,
                         CAPIO_WORKFLOW_NAME, VARIANT};
    if (given_identity && !(*given_identity == given)) {
        throw PyCapioException(
            "CAPIO was already used in this process with CAPIO_DIR=" + identity->dir +
            ", CAPIO_APP_NAME=" + identity->app + ", CAPIO_WORKFLOW_NAME=" + identity->workflow +
            " and the " + identity->variant +
            " variant: it cannot change them. Use another process");
    }
    const Identity requested{environment("CAPIO_DIR", given.dir),
                             environment("CAPIO_APP_NAME", given.app),
                             environment("CAPIO_WORKFLOW_NAME", given.workflow), VARIANT};
    if (!capio_client::in_memory && !std::filesystem::is_directory(requested.dir)) {
        throw PyCapioException("CAPIO_DIR=" + requested.dir +
                               " is not a directory: the fs variant keeps its files there");
    }
    clients.join(requested.workflow);
    try {
        start_or_attach_server(requested.workflow, requested.app, capio_server_exec_path,
                               capio_cl_config, await_server_timeout_seconds);
    } catch (...) {
        clients.leave(-1);
        throw;
    }
    identity       = requested;
    given_identity = given;
    capio_client::connect();
    initialized = true;

    if (const char *silent = std::getenv("SILENT");
        silent != nullptr && std::strcmp(silent, "OFF") == 0) {
        const auto preamble = log_preamble(requested.app);
        std::cout << preamble << "CAPIO_DIR: " << libcapio_get_capio_dir().native() << '\n'
                  << preamble << "CAPIO_APP_NAME: " << requested.app << '\n'
                  << preamble << "CAPIO_WORKFLOW_NAME: " << requested.workflow << '\n'
                  << preamble << "Variant: " << VARIANT << std::endl;
    }
    return capio_server_id;
}

void libcapio_teardown(const bool teardown_server) {
    const std::lock_guard lock(*init_mutex);
    if (initialized) {
        if (const long tid = capio_client::disconnect(); tid >= 0) {
            // The server answers nothing. It has committed the files of this process once it
            // removes its queue, which another client with the same thread id must not find
            const auto responses =
                identity->workflow + "_" + SHM_COMM_CHAN_NAME_RESP + std::to_string(tid);
            wait_until(std::chrono::seconds(5),
                       [&] { return !shm_exists(responses) || server_exited(); });
        }
        capio_client::release(); // it unlinks its queues: not before the wait
        initialized = false;
    }
    if (teardown_server && capio_server_id > 0) {
        clients.leave(capio_server_id);
        if (Platform::start_time(capio_server_id).empty()) {
            // Its first thread has ended. It can be reaped once the others have too
            wait_until(std::chrono::seconds(5), server_exited);
        }
        capio_server_id = -1;
    } else {
        clients.leave(-1);
    }
}

bool libcapio_is_initialized() { return initialized; }

std::string libcapio_variant() { return VARIANT; }

bool libcapio_in_memory() { return initialized && capio_client::in_memory; }

std::filesystem::path libcapio_get_capio_dir() {
    if (!identity) {
        throw PyCapioException("CAPIO is not initialized");
    }
    return capio_client::capio_dir();
}

void libcapio_fork_prepare() {
    if (initialized) {
        capio_client::fork_prepare();
    }
}

void libcapio_fork_parent(const int child) {
    if (initialized) {
        capio_client::fork_parent(child);
    }
}

void libcapio_fork_child() {
    // The lock may be held by a thread that the child does not have: it is left as it is
    static_cast<void>(init_mutex.release());
    init_mutex      = std::make_unique<std::mutex>();
    capio_server_id = -1; // the server is of the parent
    clients.join_again();
    capio_client::fork_child();
}

// -----------------------------------------------------------------------------
// System calls
// -----------------------------------------------------------------------------

bool libcapio_is_capio_path(const std::filesystem::path &path, const int dirfd) {
    return initialized && capio_client::capio_path(path, dirfd).has_value();
}

bool libcapio_is_capio_fd(const int fd) {
    return initialized && capio_client::fd_path(fd).has_value();
}

std::string libcapio_fd_path(const int fd) {
    const auto path = initialized ? capio_client::fd_path(fd) : std::nullopt;
    if (!path) {
        throw CapioOsError(EBADF);
    }
    return *path;
}

std::string libcapio_resolve(const std::filesystem::path &path, const int dirfd) {
    return initialized ? capio_client::capio_path(path, dirfd).value_or(path.native())
                       : path.native();
}

// Descriptors

int libcapio_open(const std::filesystem::path &path, const int flags, const mode_t mode,
                  const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    const long fd              = run([&] { return CapioOpen::openAt(dirfd, name, flags, mode); },
                                     [&] { return Kernel::openAt(dirfd, name, flags, mode); });
    if (fd >= 0 && (flags & O_APPEND) != 0 && libcapio_is_capio_fd(static_cast<int>(fd))) {
        // CAPIO moves the offset with an lseek that it expects to intercept
        libcapio_lseek(static_cast<int>(fd), 0, SEEK_END);
    }
    return static_cast<int>(fd);
}

long libcapio_close(const int fd) {
    return run([&] { return CapioClose::close(fd); }, [&] { return Kernel::close(fd); });
}

long libcapio_close_range(const unsigned first, const unsigned last, const unsigned flags) {
    return run([&] { return CapioClose::closeRange(first, last, flags); },
               [&] { return Kernel::closeRange(first, last, flags); });
}

long libcapio_dup(const int fd) {
    return run([&] { return CapioDescriptor::dup(fd); }, [&] { return Kernel::dup(fd); });
}

long libcapio_dup2(const int fd, const int fd2, const bool inheritable) {
    if (fd == fd2) { // an error for dup3
        const long result = libcapio_fcntl(fd, F_GETFD);
        return result < 0 ? result : fd2;
    }
    const int flags = inheritable ? 0 : O_CLOEXEC;
    return run([&] { return CapioDescriptor::dupOnto(fd, fd2, flags, true); },
               [&] { return Kernel::dup3(fd, fd2, flags); });
}

long libcapio_fcntl(const int fd, const int cmd, const long arg) {
    return run([&] { return CapioDescriptor::fcntl(fd, cmd, arg); },
               [&] { return Kernel::fcntl(fd, cmd, arg); });
}

long libcapio_ioctl(const int fd, const unsigned long request, const long arg) {
    return run([&] { return CapioProcess::ioctl(fd, request, arg); },
               [&] { return libc(::ioctl(fd, request, arg)); });
}

long libcapio_lseek(const int fd, const long offset, const int whence) {
    return run([&] { return CapioSeek::lseek(fd, offset, whence); },
               [&] { return Kernel::lseek(fd, offset, whence); });
}

// Data

long libcapio_read(const int fd, char *buf, const size_t size) {
    return run([&] { return CapioRead::read(fd, buf, static_cast<off64_t>(size)); },
               [&] { return Kernel::read(fd, buf, size); });
}

long libcapio_pread(const int fd, char *buf, const size_t size, const long offset) {
    return run([&] { return CapioRead::pread(fd, static_cast<off64_t>(size), offset); },
               [&] { return Kernel::pread(fd, buf, size, offset); });
}

long libcapio_readv(const int fd, const iovec *vectors, const int count) {
    return run([&] { return CapioRead::readv(fd, vectors, count); },
               [&] { return libc(::readv(fd, vectors, count)); });
}

long libcapio_preadv(const int fd, const iovec *vectors, const int count, const long offset) {
    return run([&] { return CapioRead::preadv(fd, vectors, count, offset); },
               [&] { return libc(::preadv(fd, vectors, count, offset)); });
}

long libcapio_write(const int fd, const char *buf, const size_t size) {
    return run([&] { return CapioWrite::write(fd, buf, static_cast<off64_t>(size)); },
               [&] { return Kernel::write(fd, buf, size); });
}

long libcapio_writev(const int fd, const iovec *vectors, const int count) {
    return run([&] { return CapioWrite::writev(fd, vectors, count); },
               [&] { return libc(::writev(fd, vectors, count)); });
}

void libcapio_flush() {
    if (initialized) {
        capio_client::flush();
    }
}

long libcapio_fsync(const int fd) {
    if (libcapio_in_memory() && libcapio_is_capio_fd(fd)) {
        libcapio_flush(); // no more than that: there is no disk
        return 0;
    }
    return libc(::fsync(fd)); // CAPIO has no handler of fsync
}

long libcapio_sync_file_range(const int fd, const long offset, const long count,
                              const unsigned flags) {
    return run([&] { return CapioProcess::syncFileRange(fd); },
               [&] { return libc(Platform::sync_file_range(fd, offset, count, flags)); });
}

long libcapio_copy_file_range(const int src, loff_t *src_offset, const int dst, loff_t *dst_offset,
                              const size_t count) {
    return run(
        [&] { return CapioCopy::copyFileRange(src, src_offset, dst, dst_offset, count, 0); },
        [&] { return libc(Platform::copy_file_range(src, src_offset, dst, dst_offset, count)); });
}

long libcapio_sendfile(const int out_fd, const int in_fd, loff_t *offset, const size_t count) {
    return run([&] { return CapioCopy::sendfile(out_fd, in_fd, offset, count); },
               [&] { return libc(Platform::sendfile(out_fd, in_fd, offset, count)); });
}

long libcapio_splice(const int src, loff_t *src_offset, const int dst, loff_t *dst_offset,
                     const size_t count, const unsigned flags) {
    return run(
        [&] { return CapioCopy::splice(src, src_offset, dst, count); },
        [&] { return libc(Platform::splice(src, src_offset, dst, dst_offset, count, flags)); });
}

// Metadata

long libcapio_stat(const std::filesystem::path &path, struct stat *statbuf, const int flags,
                   const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return run([&] { return CapioStat::fstatat(dirfd, name, statbuf, flags); },
               [&] { return Kernel::fstatAt(dirfd, name, statbuf, flags); });
}

long libcapio_fstat(const int fd, struct stat *statbuf) {
    return run([&] { return CapioStat::fstat(fd, statbuf); },
               [&] { return Kernel::fstat(fd, statbuf); });
}

long libcapio_statx(const std::filesystem::path &path, const int flags, const unsigned mask,
                    struct statx *statxbuf, const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return run(
        [&] { return CapioStat::statx(dirfd, name, flags, static_cast<int>(mask), statxbuf); },
        [&] { return Kernel::statx(dirfd, name, flags, mask, statxbuf); });
}

long libcapio_fstatfs(const int fd, struct statfs *statfsbuf) {
    return run([&] { return CapioStat::fstatfs(fd, statfsbuf); },
               [&] { return libc(::fstatfs(fd, statfsbuf)); });
}

long libcapio_access(const std::filesystem::path &path, const int mode, const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return run([&] { return CapioStat::faccessat(dirfd, name, mode, 0); },
               [&] { return Kernel::faccessAt(dirfd, name, mode); });
}

long libcapio_chmod(const std::filesystem::path &path, const mode_t mode, const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return run([&] { return CapioMetadata::fchmodat(dirfd, name, mode); },
               [&] { return libc(::fchmodat(dirfd, name, mode, 0)); });
}

long libcapio_fchmod(const int fd, const mode_t mode) {
    return run([&] { return CapioMetadata::fchmod(fd, mode); },
               [&] { return libc(::fchmod(fd, mode)); });
}

long libcapio_chown(const std::filesystem::path &path, const uid_t uid, const gid_t gid,
                    const int flags, const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return run([&] { return CapioMetadata::fchownat(dirfd, name, uid, gid, flags); },
               [&] { return libc(::fchownat(dirfd, name, uid, gid, flags)); });
}

long libcapio_fchown(const int fd, const uid_t uid, const gid_t gid) {
    return run([&] { return CapioMetadata::fchown(fd, uid, gid); },
               [&] { return libc(::fchown(fd, uid, gid)); });
}

long libcapio_getxattr(const std::filesystem::path &path, const char *name, void *value,
                       const size_t size, const bool follow_symlinks) {
    const std::string resolved = libcapio_resolve(path);
    const char *file           = resolved.c_str();
    return run(
        [&] {
            return follow_symlinks ? CapioMetadata::getxattr(file) : CapioMetadata::lgetxattr(file);
        },
        [&] { return libc(Platform::getxattr(file, name, value, size, follow_symlinks)); });
}

long libcapio_fgetxattr(const int fd, const char *name, void *value, const size_t size) {
    return run([&] { return CapioMetadata::fgetxattr(fd, name); },
               [&] { return libc(Platform::fgetxattr(fd, name, value, size)); });
}

long libcapio_flistxattr(const int fd, char *names, const size_t size) {
    return run([&] { return CapioMetadata::flistxattr(fd); },
               [&] { return libc(Platform::flistxattr(fd, names, size)); });
}

// Directories

long libcapio_mkdir(const std::filesystem::path &path, const mode_t mode, const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return run([&] { return CapioDirectory::mkdirAt(dirfd, name, mode); },
               [&] { return Kernel::mkdirAt(dirfd, name, mode); });
}

long libcapio_unlink(const std::filesystem::path &path, const int flags, const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    // CAPIO ends the process that removes its root
    if (libcapio_is_capio_path(path, dirfd) && resolved == libcapio_get_capio_dir()) {
        return (flags & AT_REMOVEDIR) != 0 ? -EBUSY : -EISDIR;
    }
    const char *name = resolved.c_str();
    return run([&] { return CapioDirectory::unlinkAt(dirfd, name, flags); },
               [&] { return Kernel::unlinkAt(dirfd, name, flags); });
}

long libcapio_rename(const std::filesystem::path &src, const std::filesystem::path &dst,
                     const unsigned flags, const int src_dirfd, const int dst_dirfd) {
    // Files in the memory of the server are on another file system
    if (libcapio_in_memory() &&
        libcapio_is_capio_path(src, src_dirfd) != libcapio_is_capio_path(dst, dst_dirfd)) {
        return -EXDEV;
    }
    const std::string from = libcapio_resolve(src, src_dirfd),
                      to   = libcapio_resolve(dst, dst_dirfd);
    return run(
        [&] {
            return CapioDirectory::renameAt2(src_dirfd, from.c_str(), dst_dirfd, to.c_str(), flags);
        },
        [&] { return Kernel::renameAt2(src_dirfd, from.c_str(), dst_dirfd, to.c_str(), flags); });
}

long libcapio_getdents(const int fd, char *buf, const size_t size) {
    return run(
        [&] {
            return CapioDirectory::getdents64(fd, reinterpret_cast<linux_dirent64 *>(buf),
                                              static_cast<off64_t>(size));
        },
        [&] { return libc(Platform::getdents64(fd, buf, size)); });
}

long libcapio_chdir(const std::filesystem::path &path) {
    const std::string resolved = libcapio_resolve(path);
    const char *name           = resolved.c_str();
    return run([&] { return CapioDirectory::chdir(name); }, [&] { return Kernel::chdir(name); });
}

long libcapio_fchdir(const int fd) {
    return run([&] { return CapioDirectory::fchdir(fd); }, [&] { return Kernel::fchdir(fd); });
}

long libcapio_getcwd(char *buf, const size_t size) {
    return run([&] { return CapioDirectory::getcwd(buf, size); },
               [&] { return Kernel::getcwd(buf, size); });
}

// Process

long libcapio_umask(const mode_t mask) {
    return run([&] { return CapioProcess::umask(mask); }, [&] { return Kernel::umask(mask); });
}

long libcapio_execve(const char *path, char *const argv[], char *const envp[]) {
    return run([] { return CapioProcess::execve(); },
               [&] { return libc(::execve(path, argv, envp)); });
}
