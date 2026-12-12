// The macOS implementation of libcapio.hpp. There are no system call handlers to reuse, as CAPIO's
// are made of Linux calls: each function talks to the server with CAPIO's requests and caches,
// as the handler of the same call does. Only the memory variant, and only one thread.

#ifndef PYCAPIO_PYCAPIO_MACOS_HPP
#define PYCAPIO_PYCAPIO_MACOS_HPP

#include "PyCapioException.hpp"

#include <signal.h>
#include <thread>
#include <unistd.h>

#include "libcapio.hpp"

#include "utils/data.hpp"
#include "utils/requests.hpp"

extern char **environ;

inline bool libcapio_initialized  = false;
inline int capio_server_thread_id = -1;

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

/// The server creates a shared memory object named after its workflow once it runs
inline bool capio_server_running(const std::string &workflow_name) {
    const int fd = shm_open(workflow_name.c_str(), O_RDONLY, 0);
    if (fd == -1) {
        return false;
    }
    close(fd);
    return true;
}

int bootstrap_capio_server(const std::filesystem::path &CAPIO_DIR,
                           const std::string &CAPIO_WORKFLOW_NAME,
                           const std::string &capio_server_exec_path,
                           const std::string &capio_cl_config,
                           const int await_server_timeout_seconds) {
    if (capio_server_running(CAPIO_WORKFLOW_NAME)) {
        return -1;
    }

    const StartupSemaphore boot_lock(CAPIO_WORKFLOW_NAME);
    if (!boot_lock) { // another process is starting it
        std::this_thread::sleep_for(std::chrono::seconds(await_server_timeout_seconds + 1));
        return -1;
    }

    std::filesystem::path exec_path = capio_server_exec_path;
    if (capio_server_exec_path == "capio_server") {
        std::stringstream paths(std::getenv("PATH"));
        for (std::string item; std::getline(paths, item, ':');) {
            if (std::filesystem::exists(std::filesystem::path(item) / "capio_server")) {
                exec_path = std::filesystem::path(item) / "capio_server";
                break;
            }
        }
    }
    if (!std::filesystem::exists(exec_path)) {
        throw PyCapioException("Could not locate capio_server executable in PATH!");
    }

    std::vector<std::string> args = {exec_path.string()};
    if (!capio_cl_config.empty()) {
        args.emplace_back("-o");
        args.emplace_back("capiocl.config_path=" + capio_cl_config);
    }
    std::vector<char *> argv;
    for (auto &arg : args) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid == 0) {
        // CAPIO_DIR and CAPIO_WORKFLOW_NAME are in the environment already
        execve(argv[0], argv.data(), environ);
        _exit(EXIT_FAILURE);
    }
    if (pid < 0) {
        throw PyCapioException("Failed to fork the CAPIO server: " +
                               std::string(std::strerror(errno)));
    }

    // without a server, the handshake would wait forever
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(await_server_timeout_seconds);
    while (!capio_server_running(CAPIO_WORKFLOW_NAME)) {
        if (std::chrono::steady_clock::now() > deadline) {
            kill(pid, SIGTERM);
            throw PyCapioException("The CAPIO server did not start in time");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return pid;
}

int libcapio_init(const std::filesystem::path &CAPIO_DIR, const std::string &CAPIO_APP_NAME,
                  const std::string &CAPIO_WORKFLOW_NAME, const std::string &capio_server_exec_path,
                  const std::string &capio_cl_config, const int await_server_timeout_seconds) {
    if (libcapio_initialized) {
        return capio_server_thread_id;
    }

    setenv("CAPIO_APP_NAME", CAPIO_APP_NAME.c_str(), 0);
    // resolved here, as the directory needs not exist: /tmp is a link to /private/tmp on macOS
    const char *env_dir = std::getenv("CAPIO_DIR");
    const auto dir      = std::filesystem::weakly_canonical(
        std::filesystem::absolute(env_dir ? std::filesystem::path(env_dir) : CAPIO_DIR));
    setenv("CAPIO_DIR", dir.c_str(), 1);
    setenv("CAPIO_WORKFLOW_NAME", CAPIO_WORKFLOW_NAME.c_str(), 0);

    // the names read from the environment, which wins over the arguments
    const std::string workflow = get_capio_workflow_name();
    const auto pid = bootstrap_capio_server(CAPIO_DIR, workflow, capio_server_exec_path,
                                            capio_cl_config, await_server_timeout_seconds);
    if (pid > 0) {
        capio_server_thread_id = pid;
    } else if (!capio_server_running(workflow)) {
        throw PyCapioException("The CAPIO server is not running");
    }

    fd_table = new FileDescriptorTable();
    initialize_data_queues(capio_tid());
    init_client(capio_tid());
    handshake_named_request(capio_tid(), getpid(), get_capio_app_name());

    libcapio_initialized = true;
    return capio_server_thread_id;
}

void libcapio_teardown(const bool teardown_server) {
    if (!libcapio_initialized) {
        return;
    }
    for (const int fd : fd_table->fds()) {
        libcapio_close(fd);
    }
    exit_group_request(capio_tid());
    if (teardown_server && capio_server_thread_id > 0) {
        kill(capio_server_thread_id, SIGTERM);
        capio_server_thread_id = -1;
    }
    libcapio_initialized = false;
}

/// @brief The path as CAPIO knows it, with the symbolic links resolved (/tmp is one on macOS), or
/// an empty path if it is not in CAPIO_DIR
inline std::filesystem::path capio_client_path(const char *path) {
    if (!libcapio_initialized) {
        return {};
    }
    const auto resolved = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
    return is_capio_path(resolved) ? resolved : std::filesystem::path{};
}

inline bool is_capio_fd(const int fd) { return libcapio_initialized && fd_table->contains(fd); }

int libcapio_open(const char *path, int flags, mode_t mode) {
    const auto capio_path = capio_client_path(path);
    if (capio_path.empty()) {
        return open(path, flags, mode);
    }
    const long tid = capio_tid();
    // the descriptor reserves the number of the CAPIO file
    const int fd   = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    write_cache->flush();
    const off64_t result = (flags & O_EXCL)
                               ? create_exclusive_request(fd, capio_path, tid, mode & 07777)
                           : (flags & O_CREAT) ? create_request(fd, capio_path, tid, mode & 07777)
                                               : open_request(fd, capio_path, tid);
    if (result == CAPIO_REPLY_EXCLUDED) {
        close(fd);
        return open(path, flags, mode);
    }
    if (result == 1) {
        close(fd);
        errno = (flags & O_EXCL) ? EEXIST : ENOENT;
        return -1;
    }

    fd_table->add(fd, capio_path, 0, CAPIO_DEFAULT_FILE_INITIAL_SIZE, flags, true);
    if (flags & O_APPEND) {
        libcapio_lseek(fd, 0, SEEK_END);
    }
    return fd;
}

long libcapio_read(const int fd, char *buf, const size_t size) {
    if (!is_capio_fd(fd)) {
        return read(fd, buf, size);
    }
    write_cache->flush();
    return capio_cached_read(fd, buf, static_cast<off64_t>(size));
}

long libcapio_write(const int fd, const char *buf, const size_t size) {
    if (!is_capio_fd(fd)) {
        return write(fd, buf, size);
    }
    capio_cached_write(fd, buf, static_cast<off64_t>(size));
    return static_cast<long>(size);
}

long libcapio_close(const int fd) {
    if (!is_capio_fd(fd)) {
        return close(fd);
    }
    write_cache->flush();
    read_cache->flush(fd);
    return fd_table->close(fd, [fd](const long) { close_request(fd, capio_tid()); });
}

long libcapio_readdir(const int fd, dirent64 *entry) {
    if (!is_capio_fd(fd)) {
        throw PyCapioException("ERROR: libcapio readdir on non CAPIO directory not yet supported");
    }
    return capio_cached_read(fd, entry, sizeof(linux_dirent64), true, true);
}

long libcapio_mkdir(const char *path, int mode) {
    const auto capio_path = capio_client_path(path);
    if (capio_path.empty()) {
        throw PyCapioException("ERROR: libcapio mkdir on non CAPIO directory not yet supported");
    }
    const off64_t result = mkdir_request(capio_path, capio_tid(), mode & 07777);
    if (result == CAPIO_REPLY_EXCLUDED) {
        return mkdir(path, mode);
    }
    if (result == 1) {
        errno = EEXIST;
        return -1;
    }
    fd_table->addPath(capio_path);
    return 0;
}

long libcapio_lseek(int fd, long offset, int whence) {
    if (!is_capio_fd(fd)) {
        return lseek(fd, offset, whence);
    }
    write_cache->flush();
    if (whence == SEEK_CUR) {
        offset += fd_table->offset(fd);
    } else if (whence == SEEK_END) {
        offset += seek_end_request(fd, capio_tid());
    } else if (whence != SEEK_SET) {
        offset = -1; // SEEK_HOLE and SEEK_DATA are not supported
    }
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    }
    capio_set_fd_offset(fd, offset, capio_tid());
    return offset;
}

long libcapio_stat(const char *path, struct stat *statbuf) {
    const auto capio_path = capio_client_path(path);
    if (capio_path.empty()) {
        return lstat(path, statbuf);
    }
    write_cache->flush();
    const struct stat file = stat_request(capio_path, capio_tid());
    if (file.st_size == CAPIO_REPLY_EXCLUDED) {
        return lstat(path, statbuf);
    }
    if (file.st_size == -1) {
        errno = ENOENT;
        return -1;
    }
    *statbuf = file;
    return 0;
}

#endif // PYCAPIO_PYCAPIO_MACOS_HPP
