#include "libcapio.hpp"

#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include <csignal>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common/path.hpp"
#include "common/syscall.hpp"

#include "syscall/capio_syscall_adapter.hpp"
#include "utils/client_requests.hpp"
#include "utils/path_resolver.hpp"
#include "utils/process_state.hpp"
#include "utils/thread_context.hpp"

#include "PyCapioException.hpp"

namespace {

bool initialized      = false;
pid_t capio_server_id = -1; ///< PID of the server, if this process started it

/// The client of the process. CAPIO keeps one for each thread, and its server knows the
/// descriptors by thread: a Python file object is used from any thread, so they share this one.
ThreadContext *client = nullptr;

/// Protects the client. Replaced in the child of a fork, where its owner may not exist
auto client_mutex = std::make_unique<std::mutex>();

/// Whether the parent of the next forked child announces it to the server
bool announces_child = false;

/// The names CAPIO read from the environment, once for the whole process
struct Identity {
    std::string dir, app, workflow;
    bool operator==(const Identity &other) const {
        return dir == other.dir && app == other.app && workflow == other.workflow;
    }
};
std::optional<Identity> identity;
std::optional<Identity> given_identity; ///< The arguments of the first libcapio_init

/// CAPIO_DIR as it was given: it may reach the real one through a symbolic link
std::filesystem::path given_capio_dir;

std::string log_preamble() {
    char host_name[HOST_NAME_MAX + 1]{};
    gethostname(host_name, HOST_NAME_MAX);
    return "[[LIBCAPIO::" + std::string(host_name) + "::" + ProcessState::appName() +
           "::" + std::to_string(getpid()) + "]] ";
}

/// The environment variable @p name, set to @p fallback first if it is unset
std::string environment(const char *name, const std::string &fallback) {
    setenv(name, fallback.c_str(), 0);
    return std::getenv(name);
}

bool shm_ready(const std::string &name) {
    struct stat info{};
    return stat(("/dev/shm/" + name).c_str(), &info) == 0 && info.st_size > 0;
}

bool shm_exists(const std::string &name) { return access(("/dev/shm/" + name).c_str(), F_OK) == 0; }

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

void start_or_attach_server(const std::string &workflow, const std::string &exec_path,
                            const std::string &capio_cl_config, const int timeout_seconds) {
    const StartupSemaphore boot_lock(workflow);
    if (boot_lock && !shm_exists(workflow)) {
        capio_server_id = spawn_server(exec_path, capio_cl_config);
        std::cout << log_preamble() << "Started CAPIO server with PID: " << capio_server_id
                  << std::endl;
    }
    // The server makes the queue of the requests last: a client that starts before it would wait
    // forever for an answer
    const std::string requests = workflow + "_" + SHM_COMM_CHAN_NAME;
    bool exited                = false;
    const bool ready           = wait_until(std::chrono::seconds(timeout_seconds), [&] {
        exited = server_exited();
        return exited || (shm_exists(workflow) && shm_ready(requests));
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

/// Point the variables of CAPIO, which are of the thread, to the client of the process
void use_client() {
    thread_context  = client;
    cache           = client != nullptr ? &client->getCache() : nullptr;
    client_requests = client != nullptr ? &client->getRequests() : nullptr;
}

bool under(const std::filesystem::path &directory, const std::filesystem::path &path) {
    return !directory.empty() && PathResolver::isPrefix(directory, path);
}

/// The absolute path of @p path if CAPIO handles it, nothing otherwise
std::optional<std::string> capio_path(const std::filesystem::path &path, const int dirfd) {
    if (!initialized || path.empty()) {
        return {};
    }
    std::filesystem::path absolute = path;
    if (path.is_relative()) {
        if (dirfd != AT_FDCWD) {
            char link[PATH_MAX + 1]{};
            const auto known = fd_table->findPath(dirfd);
            if (!known &&
                readlink(("/proc/self/fd/" + std::to_string(dirfd)).c_str(), link, PATH_MAX) < 0) {
                return {};
            }
            absolute = std::filesystem::path(known ? *known : link) / path;
        } else if (PathResolver::isCapioPath(process_state->currentDir())) {
            absolute = process_state->currentDir() / path;
        } else {
            std::error_code error;
            absolute = std::filesystem::current_path(error) / path;
            if (error) {
                return {};
            }
        }
    }
    absolute = PathResolver::normalPath(absolute);
    if (!PathResolver::isCapioPath(absolute) && under(given_capio_dir, absolute)) {
        absolute = PathResolver::normalPath(PathResolver::capioDir() /
                                            absolute.lexically_relative(given_capio_dir));
    }
    if (!PathResolver::isCapioPath(absolute) || is_forbidden_path(absolute.native())) {
        return {};
    }
    return absolute.native();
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
                  const std::string &capio_cl_config, const int await_server_timeout_seconds) {
    const std::lock_guard lock(*client_mutex);
    if (initialized) {
        return capio_server_id;
    }

    const Identity given{std::filesystem::absolute(CAPIO_DIR).string(), CAPIO_APP_NAME,
                         CAPIO_WORKFLOW_NAME};
    if (given_identity && !(*given_identity == given)) {
        throw PyCapioException(
            "CAPIO was already used in this process with CAPIO_DIR=" + identity->dir +
            ", CAPIO_APP_NAME=" + identity->app + ", CAPIO_WORKFLOW_NAME=" + identity->workflow +
            ": it cannot change them. Use another process");
    }
    const Identity requested{environment("CAPIO_DIR", given.dir),
                             environment("CAPIO_APP_NAME", given.app),
                             environment("CAPIO_WORKFLOW_NAME", given.workflow)};
    start_or_attach_server(requested.workflow, capio_server_exec_path, capio_cl_config,
                           await_server_timeout_seconds);
    identity        = requested;
    given_identity  = given;
    given_capio_dir = PathResolver::normalPath(std::filesystem::absolute(requested.dir));

    // From here on, as the constructor of CAPIO's interception library does
    if (process_state == nullptr) {
        FileDescriptorTable::protectAcrossFork();
        // with the CAPIO descriptors of the program before an exec, if any
        process_state = new ProcessState(ThreadContext::currentTid());
    } else {
        process_state = new ProcessState(); // never deleted, as in CAPIO
    }
    fd_table = &process_state->getFdTable();
    ThreadContext::initialize();
    client = thread_context;
    for (const int fd : fd_table->closedByExec()) {
        client_requests->close(fd);
    }
    initialized = true;

    if (const char *silent = std::getenv("SILENT");
        silent != nullptr && std::strcmp(silent, "OFF") == 0) {
        const auto preamble = log_preamble();
        std::cout << preamble << "CAPIO_DIR: " << PathResolver::capioDir().native() << '\n'
                  << preamble << "CAPIO_APP_NAME: " << requested.app << '\n'
                  << preamble << "CAPIO_WORKFLOW_NAME: " << requested.workflow << std::endl;
    }
    return capio_server_id;
}

void libcapio_teardown(const bool teardown_server) {
    const std::lock_guard lock(*client_mutex);
    if (initialized) {
        use_client();
        // A forked child that made no CAPIO call is not a client: it has nothing to end
        if (!ThreadContext::isCreatingProcess()) {
            const auto responses = identity->workflow + "_" + SHM_COMM_CHAN_NAME_RESP +
                                   std::to_string(ThreadContext::currentTid());
            CapioProcess::exitGroup();
            // The server answers nothing. It has committed the files of this process once it
            // removes its queue, which another client with the same thread id must not find
            wait_until(std::chrono::seconds(5),
                       [&] { return !shm_exists(responses) || server_exited(); });
        }
        client = nullptr; // never deleted: that would unlink the queue all the clients share
        use_client();
        initialized = false;
    }
    if (teardown_server && capio_server_id > 0) {
        kill(capio_server_id, SIGTERM);
        wait_until(std::chrono::seconds(20), server_exited);
        capio_server_id = -1;
    }
}

bool libcapio_is_initialized() { return initialized; }

std::filesystem::path libcapio_get_capio_dir() {
    if (!identity) {
        throw PyCapioException("CAPIO is not initialized");
    }
    return PathResolver::capioDir();
}

void libcapio_fork_prepare() {
    if (initialized) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        cache->flushWrites(); // the child must find what this process wrote
        ThreadContext::noteClone(0);
        announces_child = true;
    }
}

void libcapio_fork_parent(const int child) {
    if (announces_child) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        announces_child = false;
        ThreadContext::cloneParent(child); // does nothing for a fork that failed
    }
}

void libcapio_fork_child() {
    // The lock may be held by a thread that the child does not have: it is left as it is
    static_cast<void>(client_mutex.release());
    client_mutex    = std::make_unique<std::mutex>();
    capio_server_id = -1; // the server is of the parent
    if (initialized) {
        use_client();
        ThreadContext::deferSetup(announces_child);
    }
    announces_child = false;
}

// -----------------------------------------------------------------------------
// System calls
// -----------------------------------------------------------------------------

long libcapio_syscall(const long number, const long arg0, const long arg1, const long arg2,
                      const long arg3, const long arg4, const long arg5) {
    static constexpr auto table = CapioSyscallAdapter::buildSyscallTable();
    if (initialized && number >= 0 && number < CapioSyscallAdapter::tableSize) {
        const std::lock_guard lock(*client_mutex);
        use_client();
        // The child of a fork becomes a client at its first call
        if (ThreadContext::isCreatingProcess()) {
            ThreadContext::settle(true, false);
            client = thread_context;
        }
        if (const CPResult_t result = table[number](arg0, arg1, arg2, arg3, arg4, arg5)) {
            return *result;
        }
    }
    return syscall_no_intercept(number, arg0, arg1, arg2, arg3, arg4, arg5);
}

bool libcapio_is_capio_path(const std::filesystem::path &path, const int dirfd) {
    return capio_path(path, dirfd).has_value();
}

bool libcapio_is_capio_fd(const int fd) { return initialized && fd_table->isFile(fd); }

std::string libcapio_fd_path(const int fd) {
    const auto path = initialized ? fd_table->findPath(fd) : std::nullopt;
    if (!path) {
        throw CapioOsError(EBADF);
    }
    return *path;
}

std::string libcapio_resolve(const std::filesystem::path &path, const int dirfd) {
    return capio_path(path, dirfd).value_or(path.native());
}

int libcapio_open(const std::filesystem::path &path, const int flags, const mode_t mode,
                  const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    const long fd =
        libcapio_syscall(SYS_openat, dirfd, reinterpret_cast<long>(resolved.c_str()), flags, mode);
    if (fd >= 0 && (flags & O_APPEND) != 0 && libcapio_is_capio_fd(static_cast<int>(fd))) {
        // CAPIO moves the offset with an lseek that it expects to intercept
        libcapio_lseek(static_cast<int>(fd), 0, SEEK_END);
    }
    return static_cast<int>(fd);
}

long libcapio_read(const int fd, char *buf, const size_t size) {
    return libcapio_syscall(SYS_read, fd, reinterpret_cast<long>(buf), static_cast<long>(size));
}

long libcapio_write(const int fd, const char *buf, const size_t size) {
    return libcapio_syscall(SYS_write, fd, reinterpret_cast<long>(buf), static_cast<long>(size));
}

long libcapio_close(const int fd) { return libcapio_syscall(SYS_close, fd); }

long libcapio_getdents(const int fd, char *buf, const size_t size) {
    return libcapio_syscall(SYS_getdents64, fd, reinterpret_cast<long>(buf),
                            static_cast<long>(size));
}

long libcapio_lseek(const int fd, const long offset, const int whence) {
    return libcapio_syscall(SYS_lseek, fd, offset, whence);
}

long libcapio_stat(const std::filesystem::path &path, struct stat *statbuf, const int flags,
                   const int dirfd) {
    const std::string resolved = libcapio_resolve(path, dirfd);
    return libcapio_syscall(SYS_newfstatat, dirfd, reinterpret_cast<long>(resolved.c_str()),
                            reinterpret_cast<long>(statbuf), flags);
}

void libcapio_flush() {
    const std::lock_guard lock(*client_mutex);
    if (initialized && !ThreadContext::isCreatingProcess()) {
        use_client();
        cache->flushWrites();
    }
}
