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
#include <dlfcn.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common/platform.hpp"

#include "CapioClient.hpp"
#include "Platform.hpp"
#include "PyCapioException.hpp"

namespace {

/// The variant that this process loaded. It is never unloaded
std::atomic<const CapioClient *> client = nullptr;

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

/// Load the client library of @p variant, which is next to the Python module
const CapioClient *load_client(const std::string &variant) {
    Dl_info module{};
    dladdr(reinterpret_cast<const void *>(&libcapio_init), &module);
    const auto path =
        std::filesystem::path(module.dli_fname).parent_path() / ("_capio_" + variant + ".so");
    void *library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    void *getter  = library != nullptr ? dlsym(library, PYCAPIO_CLIENT_SYMBOL) : nullptr;
    if (getter == nullptr) {
        throw PyCapioException(std::string("Could not load the CAPIO client: ") + dlerror());
    }
    return reinterpret_cast<CapioClientGetter>(getter)();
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
    if (boot_lock && !Platform::server_exists(workflow)) {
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
        return exited || (Platform::server_exists(workflow) && Platform::shm_ready(requests));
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
    if (variant != PYCAPIO_MEMORY_VARIANT && variant != PYCAPIO_FS_VARIANT) {
        throw PyCapioException("Unknown CAPIO variant '" + variant + "': use '" +
                               PYCAPIO_MEMORY_VARIANT + "' or '" + PYCAPIO_FS_VARIANT + "'");
    }
    if (initialized && identity->variant == variant) {
        return capio_server_id;
    }

    const Identity given{std::filesystem::absolute(CAPIO_DIR).string(), CAPIO_APP_NAME,
                         CAPIO_WORKFLOW_NAME, variant};
    if (given_identity && !(*given_identity == given)) {
        throw PyCapioException(
            "CAPIO was already used in this process with CAPIO_DIR=" + identity->dir +
            ", CAPIO_APP_NAME=" + identity->app + ", CAPIO_WORKFLOW_NAME=" + identity->workflow +
            " and the " + identity->variant +
            " variant: it cannot change them. Use another process");
    }
    const Identity requested{environment("CAPIO_DIR", given.dir),
                             environment("CAPIO_APP_NAME", given.app),
                             environment("CAPIO_WORKFLOW_NAME", given.workflow), variant};
    if (variant == PYCAPIO_FS_VARIANT && !std::filesystem::is_directory(requested.dir)) {
        throw PyCapioException("CAPIO_DIR=" + requested.dir +
                               " is not a directory: the fs variant keeps its files there");
    }
    if (client == nullptr) {
        client = load_client(variant);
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
    client.load()->connect();
    initialized = true;

    if (const char *silent = std::getenv("SILENT");
        silent != nullptr && std::strcmp(silent, "OFF") == 0) {
        const auto preamble = log_preamble(requested.app);
        std::cout << preamble << "CAPIO_DIR: " << libcapio_get_capio_dir().native() << '\n'
                  << preamble << "CAPIO_APP_NAME: " << requested.app << '\n'
                  << preamble << "CAPIO_WORKFLOW_NAME: " << requested.workflow << '\n'
                  << preamble << "Variant: " << variant << std::endl;
    }
    return capio_server_id;
}

void libcapio_teardown(const bool teardown_server) {
    const std::lock_guard lock(*init_mutex);
    if (initialized) {
        if (const long tid = client.load()->disconnect(); tid >= 0) {
            // The server answers nothing. It has committed the files of this process once it
            // removes its queue, which another client with the same thread id must not find
            const auto responses =
                identity->workflow + "_" + SHM_COMM_CHAN_NAME_RESP + std::to_string(tid);
            wait_until(std::chrono::seconds(5),
                       [&] { return !Platform::shm_exists(responses) || server_exited(); });
        }
        client.load()->release(); // it unlinks its queues: not before the wait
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

std::string libcapio_variant() { return identity ? identity->variant : ""; }

bool libcapio_in_memory() { return initialized && client.load()->in_memory; }

std::filesystem::path libcapio_get_capio_dir() {
    if (!identity) {
        throw PyCapioException("CAPIO is not initialized");
    }
    return client.load()->capio_dir();
}

void libcapio_fork_prepare() {
    if (initialized) {
        client.load()->fork_prepare();
    }
}

void libcapio_fork_parent(const int child) {
    if (initialized) {
        client.load()->fork_parent(child);
    }
}

void libcapio_fork_child() {
    // The lock may be held by a thread that the child does not have: it is left as it is
    static_cast<void>(init_mutex.release());
    init_mutex      = std::make_unique<std::mutex>();
    capio_server_id = -1; // the server is of the parent
    clients.join_again();
    if (client != nullptr) {
        client.load()->fork_child();
    }
}

// -----------------------------------------------------------------------------
// System calls
// -----------------------------------------------------------------------------

const CapioClient *libcapio_client() { return initialized ? client.load() : nullptr; }

bool libcapio_is_capio_path(const std::filesystem::path &path, const int dirfd) {
    return initialized && client.load()->capio_path(path, dirfd).has_value();
}

bool libcapio_is_capio_fd(const int fd) {
    return initialized && client.load()->fd_path(fd).has_value();
}

std::string libcapio_fd_path(const int fd) {
    const auto path = initialized ? client.load()->fd_path(fd) : std::nullopt;
    if (!path) {
        throw CapioOsError(EBADF);
    }
    return *path;
}

std::string libcapio_resolve(const std::filesystem::path &path, const int dirfd) {
    return initialized ? client.load()->capio_path(path, dirfd).value_or(path.native())
                       : path.native();
}

int libcapio_open(const std::filesystem::path &path, const int flags, const mode_t mode,
                  const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    const long fd =
        libcapio_run([&](const CapioClient &c) { return c.openat(dirfd, name, flags, mode); },
                     [&] { return ::openat(dirfd, name, flags, mode); });
    if (fd >= 0 && (flags & O_APPEND) != 0 && libcapio_is_capio_fd(static_cast<int>(fd))) {
        // CAPIO moves the offset with an lseek that it expects to intercept
        libcapio_lseek(static_cast<int>(fd), 0, SEEK_END);
    }
    return static_cast<int>(fd);
}

long libcapio_read(const int fd, char *buf, const size_t size) {
    return libcapio_run([&](const CapioClient &c) { return c.read(fd, buf, size); },
                        [&] { return ::read(fd, buf, size); });
}

long libcapio_write(const int fd, const char *buf, const size_t size) {
    return libcapio_run([&](const CapioClient &c) { return c.write(fd, buf, size); },
                        [&] { return ::write(fd, buf, size); });
}

long libcapio_close(const int fd) {
    return libcapio_run([&](const CapioClient &c) { return c.close(fd); },
                        [&] { return ::close(fd); });
}

long libcapio_getdents(const int fd, char *buf, const size_t size) {
    return libcapio_run(
        [&](const CapioClient &c) {
            return c.getdents64(fd, reinterpret_cast<linux_dirent64 *>(buf), size);
        },
        [&] { return Platform::getdents64(fd, buf, size); });
}

long libcapio_lseek(const int fd, const long offset, const int whence) {
    return libcapio_run([&](const CapioClient &c) { return c.lseek(fd, offset, whence); },
                        [&] { return ::lseek(fd, offset, whence); });
}

long libcapio_fcntl(const int fd, const int cmd, const long arg) {
    return libcapio_run([&](const CapioClient &c) { return c.fcntl(fd, cmd, arg); },
                        [&] { return ::fcntl(fd, cmd, arg); });
}

long libcapio_getcwd(char *buf, const size_t size) {
    return libcapio_run([&](const CapioClient &c) { return c.getcwd(buf, size); },
                        [&] {
                            // As the system call: the length of the path with its terminator
                            return ::getcwd(buf, size) == nullptr
                                       ? -1L
                                       : static_cast<long>(std::strlen(buf)) + 1;
                        });
}

long libcapio_stat(const std::filesystem::path &path, struct stat *statbuf, const int flags,
                   const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const char *name           = resolved.c_str();
    return libcapio_run(
        [&](const CapioClient &c) { return c.fstatat(dirfd, name, statbuf, flags); },
        [&] { return ::fstatat(dirfd, name, statbuf, flags); });
}

void libcapio_flush() {
    if (initialized) {
        client.load()->flush();
    }
}

long libcapio_fsync(const int fd) {
    if (libcapio_in_memory() && libcapio_is_capio_fd(fd)) {
        libcapio_flush(); // no more than that: there is no disk
        return 0;
    }
    return ::fsync(fd) == -1 ? -errno : 0; // CAPIO has no handler of fsync
}
